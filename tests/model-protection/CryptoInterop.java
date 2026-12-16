// Desktop JCA interoperability check. All decrypted data stays in memory.
import java.nio.*;
import java.nio.file.*;
import java.security.*;
import java.security.spec.*;
import java.util.*;
import javax.crypto.*;
import javax.crypto.spec.*;
import static java.nio.charset.StandardCharsets.US_ASCII;
import static java.util.Arrays.copyOfRange;

class CryptoInterop {
    static byte[] hash(byte[] bytes) throws Exception {
        return MessageDigest.getInstance("SHA-256").digest(bytes);
    }
    static void check(boolean ok) { if (!ok) throw new IllegalArgumentException("Invalid fixture"); }
    static byte[] verify(byte[] spki, String domain, byte[] bytes, byte[] signature) throws Exception {
        var key = KeyFactory.getInstance("EC").generatePublic(new X509EncodedKeySpec(spki));
        var verifier = Signature.getInstance("SHA256withECDSAinP1363Format");
        verifier.initVerify(key);
        verifier.update(domain.getBytes(US_ASCII)); verifier.update(bytes);
        check(verifier.verify(signature));
        var digest = MessageDigest.getInstance("SHA-256");
        digest.update(domain.getBytes(US_ASCII));
        return digest.digest(bytes);
    }
    public static void main(String[] args) throws Exception {
        var dir = Path.of(args[0]);
        var generator = KeyPairGenerator.getInstance("RSA");
        generator.initialize(2048);
        var keys = generator.generateKeyPair();
        var spki = keys.getPublic().getEncoded();
        var trust = Files.readAllBytes(dir.resolve("publisher.gspub"));
        var request = Files.createTempFile(dir,"jdk", ".gsreq");
        Files.write(request,ByteBuffer.allocate(318).put("GSREQ001".getBytes(US_ASCII))
            .put(new SecureRandom().generateSeed(16)).put(spki).array());
        for(int index=2; index<4; index++) {
            var model = dir.resolve(index==2?"test.eply":"test.espz");
            var license = dir.resolve(UUID.randomUUID()+".gslic");
            check(new ProcessBuilder("dotnet",args[1],"issue",dir.resolve("vault").toString(),model.toString(),
                request.toString(),license.toString()).inheritIO().start().waitFor()==0);
            var lic = Files.readAllBytes(license);
            verify(copyOfRange(trust,91,182),"GS-LICENSE-v1",copyOfRange(lic,0,360),copyOfRange(lic,360,424));
            check(Arrays.equals(hash(spki),copyOfRange(lic,72,104)));
            var rsa = Cipher.getInstance("RSA/ECB/OAEPPadding");
            rsa.init(Cipher.DECRYPT_MODE,keys.getPrivate(),new OAEPParameterSpec("SHA-256","MGF1",MGF1ParameterSpec.SHA256,PSource.PSpecified.DEFAULT));
            byte[] dek = rsa.doFinal(lic,104,256);
            try (var input = Files.newInputStream(model)) {
                byte[] h = input.readNBytes(80);
                var header = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN);
                long length = header.getLong(16);
                int n = header.getInt(24);
                check(length>0 && length<=64L<<30 && n==(length+4194303)/4194304);
                byte[] table = input.readNBytes(32*n);
                var d = verify(copyOfRange(trust,0,91),"GS-MODEL-v1",ByteBuffer.allocate(80+n*32).put(h).put(table).array(),input.readNBytes(64));
                check(Arrays.equals(d,copyOfRange(lic,40,72)));
                var actual = MessageDigest.getInstance("SHA-256");
                for(int i=0; i<n; i++) {
                    int size = (int)Math.min(length,4194304);
                    byte[] bytes = input.readNBytes(size+16);
                    check(Arrays.equals(hash(bytes),copyOfRange(table,i*32,i*32+32)));
                    var aes = Cipher.getInstance("AES/GCM/NoPadding");
                    var iv = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN).put(h,60,8).putInt(i).array();
                    aes.init(Cipher.DECRYPT_MODE,new SecretKeySpec(dek,"AES"),new GCMParameterSpec(128,iv));
                    aes.updateAAD(ByteBuffer.allocate(99).order(ByteOrder.LITTLE_ENDIAN).put("GS-BLOCK-v1".getBytes(US_ASCII)).put(h).putInt(i).putInt(size).array());
                    byte[] plain = aes.doFinal(bytes);
                    actual.update(plain); Arrays.fill(plain,(byte)0); length-=size;
                }
                check(input.read()==-1 && Arrays.equals(actual.digest(),hash(Files.readAllBytes(Path.of(args[index])))));
                System.out.println("JCA byte identity PASS " + model.getFileName());
            } finally { Arrays.fill(dek,(byte)0); }
        }
    }
}
