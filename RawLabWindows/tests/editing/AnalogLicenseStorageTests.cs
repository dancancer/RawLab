using System.Text;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

// 授权码不允许明文落盘：加密失败即写入失败，读取时不接受明文。
[Trait("Category", "Model")]
public sealed class AnalogLicenseStorageTests
{
    private const string Token = "RLA1-test-token-payload";

    // 仅用于测试的可逆“加密”，真实路径由 DPAPI 往返测试覆盖。
    private static byte[]? FakeProtect(byte[] input) => [.. input.Select(b => (byte)(b ^ 0x5A)), 0x01];
    private static byte[]? FakeUnprotect(byte[] input) =>
        input.Length > 1 && input[^1] == 0x01 ? [.. input[..^1].Select(b => (byte)(b ^ 0x5A))] : null;

    private static string TempFile() => Path.Combine(Path.GetTempPath(), "rawlab-license-" + Guid.NewGuid().ToString("N"), "analog.license");

    private static void Cleanup(string path) { try { Directory.Delete(Path.GetDirectoryName(path)!, true); } catch { } }

    [Fact]
    public void ProtectFailureFailsWithoutWritingAnyFile()
    {
        var path = TempFile();
        try
        {
            Assert.False(AnalogBridge.TryWriteProtectedToken(path, Token, _ => null));
            Assert.False(File.Exists(path));
            Assert.Empty(Directory.Exists(Path.GetDirectoryName(path)!) ? Directory.GetFiles(Path.GetDirectoryName(path)!) : []);
            Assert.False(AnalogBridge.TryWriteProtectedToken(path, Token, _ => throw new InvalidOperationException("dpapi")));
            Assert.False(File.Exists(path));
        }
        finally { Cleanup(path); }
    }

    [Fact]
    public void ProtectedTokenIsNotPlaintextAndRoundTrips()
    {
        var path = TempFile();
        try
        {
            Assert.True(AnalogBridge.TryWriteProtectedToken(path, Token, FakeProtect));
            var raw = File.ReadAllBytes(path);
            Assert.DoesNotContain(Token, Encoding.UTF8.GetString(raw));
            Assert.Equal(Token, AnalogBridge.ReadProtectedToken(path, FakeUnprotect));
        }
        finally { Cleanup(path); }
    }

    [Fact]
    public void LegacyPlaintextFileIsRejectedAndDeleted()
    {
        var path = TempFile();
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            File.WriteAllText(path, Token);
            Assert.Null(AnalogBridge.ReadProtectedToken(path, FakeUnprotect));
            Assert.False(File.Exists(path));
        }
        finally { Cleanup(path); }
    }

    // 凭据库存不下授权码要单独说明原因，不能只把原因码甩给用户；其他原因码照旧附在通用提示后。
    [Fact]
    public void ActivationFailureExplainsCredentialStoreFailure()
    {
        Assert.Equal(Loc.Text("无法在本机安全保存授权码，请稍后重试。"),
            AnalogLicenseDialog.ActivationFailureMessage("credential_store_unavailable"));
        Assert.Equal(Loc.Format("授权验证失败：{0}", "expired"), AnalogLicenseDialog.ActivationFailureMessage("expired"));
        Assert.Equal(Loc.Format("授权验证失败：{0}", "invalid_token"), AnalogLicenseDialog.ActivationFailureMessage(""));
    }

    // 真实 DPAPI 在无交互登录会话（如 SSH 密钥登录）里可能不可用；无论可用与否，结果都必须是密文往返或干净失败。
    [Fact]
    public void RealDpapiEitherRoundTripsCiphertextOrFailsClosed()
    {
        if (!OperatingSystem.IsWindows()) return;
        var path = TempFile();
        try
        {
            if (AnalogBridge.TryWriteProtectedToken(path, Token, AnalogBridge.ProtectForTests))
            {
                Assert.DoesNotContain(Token, Encoding.UTF8.GetString(File.ReadAllBytes(path)));
                Assert.Equal(Token, AnalogBridge.ReadProtectedToken(path, AnalogBridge.UnprotectForTests));
            }
            else Assert.False(File.Exists(path));
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            File.WriteAllText(path, Token);
            Assert.Null(AnalogBridge.ReadProtectedToken(path, AnalogBridge.UnprotectForTests));
            Assert.False(File.Exists(path));
        }
        finally { Cleanup(path); }
    }
}
