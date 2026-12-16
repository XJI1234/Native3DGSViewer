package org.native3dgs.sdk

import android.net.Uri
import android.os.ParcelFileDescriptor
import androidx.test.platform.app.InstrumentationRegistry
import java.io.File
import java.security.MessageDigest
import kotlinx.coroutines.runBlocking
import org.junit.Test
import org.junit.Assume.assumeTrue

// Two-stage fixture: export a request, then supply signed files in the test app files directory.
class ModelAuthorizationTest {
    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    private val auth = ModelAuthorization(context)
    private fun file(name: String) = File(context.filesDir,name)
    private fun uri(name: String) = Uri.fromFile(file(name))
    @Test fun enroll() { file("device.gsreq").writeBytes(auth.deviceRequest()) }
    @Test fun verify() = runBlocking {
        assumeTrue(file("test.eply").exists())
        val id = auth.inspectPublisher(uri("publisher.gspub"))
        val id2 = auth.inspectPublisher(uri("second.gspub"))
        if(id !in auth.publishers()) auth.importPublisher(uri("publisher.gspub"),id)
        if(id2 !in auth.publishers()) auth.importPublisher(uri("second.gspub"),id2)
        check(auth.publishers().containsAll(listOf(id,id2)))
        for(ext in listOf("eply","espz")) {
            val name = "test.$ext"
            val license = uri("$name.gslic")
            val siblings = if(ext=="eply") mapOf("$name.gslic" to license) else
                mapOf("$name.gslic" to uri("test.eply.gslic"),"test.gslic" to license)
            val digest = MessageDigest.getInstance("SHA-256")
            ParcelFileDescriptor.AutoCloseInputStream(auth.decrypt(uri(name),name,siblings)).use { stream ->
                val buffer = ByteArray(65536)
                while(true) { val n=stream.read(buffer); if(n<0) break; digest.update(buffer,0,n) }
                buffer.fill(0)
            }
            check(digest.digest().joinToString("") { "%02x".format(it) } == file("$name.sha").readText().trim().lowercase())
            auth.importLicense(license)
            auth.decrypt(uri(name),name,emptyMap()).use { fd ->
                val result = NativeDecoder.decode(fd.fd, 1024L * 1024 * 1024, context.cacheDir.absolutePath,
                    object : DecodeObserver {
                        override fun cancelled() = false
                        override fun progress(stage: Int, done: Long, total: Long) = Unit
                    })
                check(result.fd >= 0) { result.diagnostic }
                ParcelFileDescriptor.adoptFd(result.fd).close()
            }
        }
        auth.removePublisher(id)
        check(runCatching { auth.decrypt(uri("test.eply"),"test.eply",emptyMap()).close() }.exceptionOrNull() is LicenseRequired)
        auth.removePublisher(id2)
    }
}
