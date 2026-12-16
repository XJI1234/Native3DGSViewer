using System.Buffers.Binary;
using System.Security.Cryptography;
using static System.Security.Cryptography.CryptographicOperations;

internal sealed class Publisher(string vault)
{
    const int Block = 4194304;
    static void Require(bool condition)
    {
        if (!condition) throw new InvalidDataException("格式、版本或签名不匹配");
    }
    static void Save(string path, byte[] data)
    {
        using var file = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        file.Write(data);
        file.Flush(true);
    }
    string Record(string id) => Path.Combine(vault, id + ".gsvault");
    void Store(string id, byte[] secret)
    {
        Save(Record(id), ProtectedData.Protect(secret, System.Text.Encoding.UTF8.GetBytes(id), DataProtectionScope.CurrentUser));
    }
    byte[] Load(string id) => ProtectedData.Unprotect(File.ReadAllBytes(Record(id)),
        System.Text.Encoding.UTF8.GetBytes(id), DataProtectionScope.CurrentUser);

    ECDsa SigningKey(string role)
    {
        var key = ECDsa.Create();
        var bytes = Load(role);
        try { key.ImportPkcs8PrivateKey(bytes, out _); return key; }
        catch { key.Dispose(); throw; }
        finally { ZeroMemory(bytes); }
    }
    public void Init(string publicFile)
    {
        Directory.CreateDirectory(vault);
        foreach (string role in new[] { "model", "license" })
        {
            if (File.Exists(Record(role))) continue;
            using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
            var secret = key.ExportPkcs8PrivateKey();
            try { Store(role, secret); } finally { ZeroMemory(secret); }
        }
        using var model = SigningKey("model");
        using var license = SigningKey("license");
        Save(publicFile, [.. model.ExportSubjectPublicKeyInfo(), .. license.ExportSubjectPublicKeyInfo()]);
    }
    static byte[] Id(ECDsa key) => SHA256.HashData(key.ExportSubjectPublicKeyInfo())[..16];
    static byte[] Manifest(byte[] header, byte[] table) => SHA256.HashData([.. "GS-MODEL-v1"u8, .. header, .. table]);
    static byte[] Read(Stream file, int size)
    {
        var bytes = new byte[size];
        file.ReadExactly(bytes);
        return bytes;
    }
    static int Blocks(long length)
    {
        Require(length > 0 && length <= (64L << 30));
        return checked((int)((length + Block - 1) / Block));
    }
    public void Encrypt(string input, string output, IProgress<int>? progress = null)
    {
        using var source = File.OpenRead(input);
        int count = Blocks(source.Length);
        byte[] prefix = Read(source, 4);
        source.Position = 0;
        bool ply = prefix.AsSpan(0, 3).SequenceEqual("ply"u8);
        Require(ply || prefix.AsSpan().SequenceEqual("NGSP"u8) || (prefix[0] == 31 && prefix[1] == 139));
        Require(Path.GetExtension(output).Equals(ply ? ".eply" : ".espz", StringComparison.OrdinalIgnoreCase));
        using var signer = SigningKey("model");
        var header = new byte[80];
        "GSENC001"u8.CopyTo(header);
        header[8] = 1; header[10] = (byte)(ply ? 1 : 2); header[11] = 1;
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(12), Block);
        BinaryPrimitives.WriteInt64LittleEndian(header.AsSpan(16), source.Length);
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(24), count);
        RandomNumberGenerator.Fill(header.AsSpan(28, 16));
        Id(signer).CopyTo(header, 44);
        RandomNumberGenerator.Fill(header.AsSpan(60, 8));
        byte[] table = new byte[32 * count], plain = new byte[Block], cipher = new byte[Block + 16];
        byte[] nonce = [.. header[60..68], 0, 0, 0, 0];
        byte[] aad = [.. "GS-BLOCK-v1"u8, .. header, .. new byte[8]];
        var temp = output + "." + Guid.NewGuid().ToString("N") + ".partial";
        var key = RandomNumberGenerator.GetBytes(32);
        try
        {
            using var aes = new AesGcm(key, 16);
            using (var file = new FileStream(temp, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None))
            {
                file.Position = 144 + table.Length;
                for (int i = 0; i < count; i++)
                {
                    int size = (int)Math.Min(Block, source.Length - source.Position);
                    source.ReadExactly(plain.AsSpan(0, size));
                    BinaryPrimitives.WriteInt32LittleEndian(nonce.AsSpan(8), i);
                    BinaryPrimitives.WriteInt32LittleEndian(aad.AsSpan(^8), i);
                    BinaryPrimitives.WriteInt32LittleEndian(aad.AsSpan(^4), size);
                    aes.Encrypt(nonce, plain.AsSpan(0, size), cipher.AsSpan(0, size), cipher.AsSpan(size, 16), aad);
                    SHA256.HashData(cipher.AsSpan(0, size + 16), table.AsSpan(i * 32, 32));
                    file.Write(cipher, 0, size + 16);
                    progress?.Report((i + 1) * 80 / count);
                }
                var digest = Manifest(header, table);
                file.Position = 0;
                file.Write(header); file.Write(table); file.Write(signer.SignHash(digest));
                file.Flush(true);
                file.Position = 0;
                Require(Verify(file, signer).AsSpan().SequenceEqual(digest));
                Store(Convert.ToHexString(digest), key);
            }
            File.Move(temp, output);
            progress?.Report(100);
        }
        finally { ZeroMemory(plain); ZeroMemory(key); File.Delete(temp); }
    }
    static byte[] Verify(Stream file, ECDsa model, bool full = true)
    {
        var h = Read(file, 80);
        long length = BinaryPrimitives.ReadInt64LittleEndian(h.AsSpan(16));
        int n = Blocks(length);
        Require(file.Length == 144 + length + 48L * n && h.AsSpan(0, 8).SequenceEqual("GSENC001"u8)
            && BinaryPrimitives.ReadInt32LittleEndian(h.AsSpan(24)) == n && h.AsSpan(44, 16).SequenceEqual(Id(model)));
        var hashes = Read(file, n * 32);
        var digest = Manifest(h, hashes);
        Require(model.VerifyHash(digest, Read(file, 64)));
        if (full)
        {
            var buffer = new byte[Block + 16];
            for (int i = 0; i < n; i++)
            {
                var chunk = buffer.AsSpan(0, (int)Math.Min(buffer.Length, file.Length - file.Position));
                file.ReadExactly(chunk);
                Require(SHA256.HashData(chunk).AsSpan().SequenceEqual(hashes.AsSpan(i * 32, 32)));
            }
        }
        return digest;
    }
    public void Verify(string input)
    {
        using var model = SigningKey("model");
        using var file = File.OpenRead(input);
        Verify(file, model);
    }
    public static byte[] Request(string path)
    {
        using var f = File.OpenRead(path);
        Require(f.Length == 318 && Read(f, 8).AsSpan().SequenceEqual("GSREQ001"u8));
        f.Position = 24;
        return Read(f, 294);
    }
    public void Issue(string input, byte[] device, string output) => Save(output, License(input, device));

    public void IssueBatch(string[] inputs, byte[] device, string destination, IProgress<int>? progress = null)
    {
        if (inputs.Length == 0) throw new ArgumentException("请选择加密模型");
        destination = Path.TrimEndingDirectorySeparator(Path.GetFullPath(destination));
        if (Directory.Exists(destination) || File.Exists(destination))
            throw new IOException("请指定一个尚不存在的输出目录");
        var files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < inputs.Length; i++)
        {
            string name = Path.GetFileName(inputs[i]) + ".gslic";
            if (files.ContainsKey(name)) throw new IOException("模型文件同名，请重命名后重试：" + name);
            try { files.Add(name, License(inputs[i], device)); }
            catch (Exception e) { throw new InvalidDataException($"{name} 签发失败：{e.Message}", e); }
            progress?.Report((i + 1) * 90 / inputs.Length);
        }
        string staging = Path.Combine(Path.GetDirectoryName(destination)!, ".gsbatch-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(staging);
        try
        {
            foreach (var (name, bytes) in files) Save(Path.Combine(staging, name), bytes);
            Directory.Move(staging, destination);
        }
        catch
        {
            foreach (var name in files.Keys) File.Delete(Path.Combine(staging, name));
            Directory.Delete(staging);
            throw;
        }
    }

    byte[] License(string input, byte[] device)
    {
        using var signer = SigningKey("license");
        using var model = SigningKey("model");
        using var file = File.OpenRead(input);
        var digest = Verify(file, model, false);
        using var rsa = RSA.Create();
        rsa.ImportSubjectPublicKeyInfo(device, out int used);
        Require(used == 294 && rsa.KeySize == 2048 && rsa.ExportParameters(false).Exponent!.AsSpan().SequenceEqual(new byte[]{1,0,1})
            && device.AsSpan().SequenceEqual(rsa.ExportSubjectPublicKeyInfo()));
        var key = Load(Convert.ToHexString(digest));
        try
        {
            byte[] body = [.. "GSLIC001"u8, .. Id(signer), .. RandomNumberGenerator.GetBytes(16), .. digest,
                .. SHA256.HashData(device), .. rsa.Encrypt(key, RSAEncryptionPadding.OaepSHA256)];
            return [.. body, .. signer.SignData([.. "GS-LICENSE-v1"u8, .. body], HashAlgorithmName.SHA256)];
        }
        finally { ZeroMemory(key); }
    }
}
