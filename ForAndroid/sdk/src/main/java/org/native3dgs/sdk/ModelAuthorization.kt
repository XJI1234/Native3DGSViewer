package org.native3dgs.sdk

import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.system.Os
import android.system.OsConstants
import android.util.Base64
import java.io.DataInputStream
import java.io.InputStream
import java.math.BigInteger
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.*
import java.security.spec.*
import javax.crypto.*
import javax.crypto.spec.*
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive

class LicenseRequired : Exception("请核对发布公钥并手动导入此设备的 .gslic 许可证")

/** Blocking document and key operations. Call on Dispatchers.IO. */
class ModelAuthorization(context: Context) {
    private val resolver = context.applicationContext.contentResolver
    private val prefs = context.getSharedPreferences("native3dgs.authorization", Context.MODE_PRIVATE)
    private fun hash(b: ByteArray) = MessageDigest.getInstance("SHA-256").digest(b)
    private fun hex(b: ByteArray) = b.joinToString("") { "%02x".format(it) }
    private fun get(name: String) = prefs.getString(name, null)?.let { Base64.decode(it, Base64.NO_WRAP) }
    private fun put(name: String, data: ByteArray) = check(prefs.edit().putString(name, Base64.encodeToString(data, Base64.NO_WRAP)).commit())
    private fun InputStream.exact(n: Int) = ByteArray(n).also { DataInputStream(this).readFully(it) }
    private fun read(uri: Uri, n: Int) = requireNotNull(resolver.openInputStream(uri)).use {
        val bytes = it.exact(n)
        require(it.read() == -1)
        bytes
    }
    private fun ec(bytes: ByteArray): PublicKey {
        require(hex(bytes.copyOf(27)) == "3059301306072a8648ce3d020106082a8648ce3d03010703420004")
        return KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(bytes))
    }
    fun fingerprint(data: ByteArray): String {
        require(data.size == 182)
        val model = data.copyOfRange(0,91)
        val license = data.copyOfRange(91,182)
        require(!model.contentEquals(license))
        ec(model)
        ec(license)
        return hex(hash(data))
    }
    fun inspectPublisher(uri: Uri) = fingerprint(read(uri,182))
    fun publishers() = prefs.all.keys.filter { it.startsWith("pub.") }.map { it.removePrefix("pub.") }.sorted()
    fun importPublisher(uri: Uri, confirmed: String) {
        val data = read(uri,182)
        require(fingerprint(data) == confirmed && confirmed !in publishers())
        put("pub.$confirmed",data)
    }
    fun removePublisher(id: String) {
        require(id in publishers())
        check(prefs.edit().remove("pub.$id").commit())
    }
    // OAEP requires MGF1-SHA256 even on older devices. Wrap the software RSA identity
    // at rest with an installation-specific, non-exportable AndroidKeyStore AES key.
    private fun wrappingKey(create: Boolean): Key {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        val alias = "native3dgs.device.v1"
        store.getKey(alias,null)?.let { return it }
        check(create)
        return KeyGenerator.getInstance("AES","AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes("GCM").setEncryptionPaddings("NoPadding").setKeySize(256).build())
            generateKey()
        }
    }
    fun deviceRequest(): ByteArray = synchronized(ModelAuthorization::class.java) {
        get("device")?.let { return@synchronized it.copyOf(318) }
        val keys = KeyPairGenerator.getInstance("RSA").apply { initialize(2048) }.generateKeyPair()
        val request = "GSREQ001".toByteArray() + SecureRandom().generateSeed(16) + keys.public.encoded
        require(request.size == 318)
        val aes = Cipher.getInstance("AES/GCM/NoPadding")
        aes.init(Cipher.ENCRYPT_MODE, wrappingKey(true))
        aes.updateAAD(request)
        val secret = keys.private.encoded
        try { put("device",request + aes.iv + aes.doFinal(secret)) } finally { secret.fill(0) }
        request
    }
    private fun verify(pub: ByteArray, domain: String, body: ByteArray, raw: ByteArray): ByteArray {
        fun integer(offset: Int): ByteArray {
            val bytes = BigInteger(1, raw.copyOfRange(offset,offset+32)).toByteArray()
            return byteArrayOf(2,bytes.size.toByte()) + bytes
        }
        val pair = integer(0) + integer(32)
        val message = domain.toByteArray() + body
        val verifier = Signature.getInstance("SHA256withECDSA")
        verifier.initVerify(ec(pub))
        verifier.update(message)
        require(verifier.verify(byteArrayOf(48,pair.size.toByte()) + pair))
        return hash(message)
    }
    private fun unwrap(lic: ByteArray, pub: ByteArray): ByteArray {
        require(lic.size == 424 && lic.copyOf(8).contentEquals("GSLIC001".toByteArray()))
        val key = pub.copyOfRange(91,182)
        require(hash(key).copyOf(16).contentEquals(lic.copyOfRange(8,24)))
        verify(key,"GS-LICENSE-v1",lic.copyOf(360),lic.copyOfRange(360,424))
        val device = requireNotNull(get("device"))
        require(hash(device.copyOfRange(24,318)).contentEquals(lic.copyOfRange(72,104)))
        val aes = Cipher.getInstance("AES/GCM/NoPadding")
        aes.init(Cipher.DECRYPT_MODE,wrappingKey(false),GCMParameterSpec(128,device,318,12))
        aes.updateAAD(device,0,318)
        val raw = aes.doFinal(device,330,device.size-330)
        try {
            val privateKey = KeyFactory.getInstance("RSA").generatePrivate(PKCS8EncodedKeySpec(raw))
            val rsa = Cipher.getInstance("RSA/ECB/OAEPPadding")
            rsa.init(Cipher.DECRYPT_MODE,privateKey,OAEPParameterSpec("SHA-256","MGF1",MGF1ParameterSpec.SHA256,PSource.PSpecified.DEFAULT))
            return rsa.doFinal(lic,104,256).also { require(it.size == 32) }
        } finally { raw.fill(0) }
    }
    private fun trusts() = publishers().mapNotNull { id ->
        runCatching { get("pub.$id")?.takeIf { fingerprint(it) == id } }.getOrNull()
    }
    fun importLicense(uri: Uri) {
        val lic = read(uri,424)
        val pub = trusts().firstOrNull { hash(it.copyOfRange(91,182)).copyOf(16).contentEquals(lic.copyOfRange(8,24)) } ?: throw LicenseRequired()
        unwrap(lic,pub).fill(0)
        put("lic."+hex(lic.copyOfRange(40,72)),lic)
    }
    /** Only direct children of the user-selected document tree. */
    fun documents(tree: Uri): Map<String,Uri> {
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree,DocumentsContract.getTreeDocumentId(tree))
        val files = linkedMapOf<String,Uri>()
        val fields = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID,DocumentsContract.Document.COLUMN_DISPLAY_NAME)
        resolver.query(children,fields,null,null,null)?.use { rows ->
            while(rows.moveToNext()) {
                val name = rows.getString(1) ?: continue
                if(name.substringAfterLast('.').lowercase() in setOf("eply","espz","gslic")) {
                    require(name !in files)
                    files[name] = DocumentsContract.buildDocumentUriUsingTree(tree,rows.getString(0))
                }
            }
        }
        return files
    }
    internal suspend fun decrypt(uri: Uri, name: String, siblings: Map<String,Uri>): ParcelFileDescriptor {
        if (Build.VERSION.SDK_INT < 30) throw UnsupportedOperationException("加密模型需要 Android 11 或更高版本")
        return requireNotNull(resolver.openInputStream(uri)).use { input ->
            val h = input.exact(80)
            val v = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN)
            val length = v.getLong(16)
            val count = v.getInt(24)
            val block = 4194304
            require(h.copyOf(8).contentEquals("GSENC001".toByteArray()) && v.getShort(8).toInt() == 1 &&
                h[10].toInt() in 1..2 && h[11].toInt() == 1 && v.getInt(12) == block && h.drop(68).all { it.toInt()==0 })
            require(length in 1..536870912L && count.toLong() == (length-1)/block+1)
            val table = input.exact(count*32)
            val pub = trusts().firstOrNull { hash(it.copyOf(91)).copyOf(16).contentEquals(h.copyOfRange(44,60)) } ?: throw LicenseRequired()
            val digest = verify(pub.copyOf(91),"GS-MODEL-v1",h+table,input.exact(64))
            val candidates = listOf("$name.gslic",name.substringBeforeLast('.')+".gslic").mapNotNull { siblings[it] }
            val licenses = candidates.asSequence().mapNotNull { runCatching { read(it,424) }.getOrNull() } + sequenceOfNotNullLicense(digest)
            val dek = licenses.firstNotNullOfOrNull { lic ->
                if (!lic.copyOfRange(40,72).contentEquals(digest)) null else runCatching { unwrap(lic,pub) }.getOrNull()
            } ?: throw LicenseRequired()
            try {
                val fd = Os.memfd_create("gs-protected",0)
                try {
                    repeat(count) { index ->
                        currentCoroutineContext().ensureActive()
                        val size = minOf(block.toLong(),length-index.toLong()*block).toInt()
                        val bytes = input.exact(size+16)
                        require(hash(bytes).contentEquals(table.copyOfRange(index*32,index*32+32)))
                        val suffix = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putInt(index).putInt(size).array()
                        val aes = Cipher.getInstance("AES/GCM/NoPadding")
                        aes.init(Cipher.DECRYPT_MODE,SecretKeySpec(dek,"AES"),GCMParameterSpec(128,h.copyOfRange(60,68)+suffix.copyOf(4)))
                        aes.updateAAD("GS-BLOCK-v1".toByteArray()+h+suffix)
                        val plain = aes.doFinal(bytes)
                        try {
                            var pos = 0
                            while(pos < size) pos += Os.write(fd,plain,pos,size-pos).also { check(it>0) }
                        } finally { plain.fill(0) }
                    }
                    require(input.read()==-1)
                    Os.lseek(fd,0,OsConstants.SEEK_SET)
                    ParcelFileDescriptor.dup(fd)
                } finally { Os.close(fd) }
            } finally { dek.fill(0) }
        }
    }
    private fun sequenceOfNotNullLicense(digest: ByteArray) = sequence { get("lic."+hex(digest))?.let { yield(it) } }
}
