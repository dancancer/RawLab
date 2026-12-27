using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace RawLab.Windows;

internal static class ExifToolSession
{
    private const string ScriptName = "exiftool.pl";

    internal static Func<ProcessStartInfo, Process?>? LauncherForTests;
    internal static string? BaseDirectoryForTests;
    internal static int CommandTimeoutMilliseconds = 60_000;

    private static readonly object Gate = new();
    private static readonly Regex ReturnCode = new(@"^RC(-?\d+)E(\d+)$", RegexOptions.Compiled);
    private static Process? process;
    private static StreamWriter? input;
    private static StreamReader? output;
    private static readonly StringBuilder StderrTail = new();
    private static readonly object StderrGate = new();
    private static long sequence;

    static ExifToolSession() => AppDomain.CurrentDomain.ProcessExit += (_, _) =>
    {
        // 宁可少一次优雅退出也不拖住应用关闭（stay_open 进程遇 EOF 会空转，不能留孤儿）。
        if (System.Threading.Monitor.TryEnter(Gate, 100))
        {
            try { Retire(); }
            finally { System.Threading.Monitor.Exit(Gate); }
        }
        else
        {
            try { process?.Kill(entireProcessTree: true); } catch { }
        }
    };

    private static (string WorkingDirectory, string Executable, string Script) ResolveRuntime()
    {
        var workingDirectory = Path.Combine(BaseDirectoryForTests ?? AppContext.BaseDirectory, "ExifTool", "exiftool_files");
        return (workingDirectory, Path.Combine(workingDirectory, "perl.exe"), Path.Combine(workingDirectory, ScriptName));
    }

    internal static string ExecutablePath()
    {
        var (_, executable, script) = ResolveRuntime();
        if (LauncherForTests is null && (!File.Exists(executable) || !File.Exists(script)))
            throw new OutputWriteException(Loc.Text("缺少 EXIF 导出组件，请重新解压完整的 RawLab 安装包。"));
        return executable;
    }

    private static ProcessStartInfo CreateStartInfo(params string[] arguments)
    {
        var (workingDirectory, _, _) = ResolveRuntime();
        var start = new ProcessStartInfo(ExecutablePath())
        {
            WorkingDirectory = workingDirectory,
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8
        };
        start.ArgumentList.Add(ScriptName);
        foreach (var arg in arguments) start.ArgumentList.Add(arg);
        start.Environment["LC_ALL"] = "C";
        start.Environment.Remove("PERL5OPT");
        start.Environment.Remove("PERL5LIB");
        start.Environment.Remove("PERLLIB"); // 没有 PERL5LIB 时 Perl 改读它
        start.Environment.Remove("PERL_UNICODE");
        return start;
    }

    internal static string Run(IEnumerable<string> arguments)
    {
        var lines = arguments.ToArray();
        if (lines.Any(line => line.Contains('\n') || line.Contains('\r')))
            throw new ArgumentException(Loc.Text("EXIF 参数不能包含换行。"));
        if (lines.Any(line => line.StartsWith("-execute", StringComparison.Ordinal)))
            throw new ArgumentException(Loc.Text("EXIF 参数不能包含 -execute。"));
        lock (Gate)
        {
            try
            {
                return Send(lines);
            }
            catch (StartupFailedException failure)
            {
                return RunSingleShot(lines, failure);
            }
        }
    }

    private sealed class StartupFailedException(Exception cause) : Exception(null, cause);

    private static string Send(string[] lines)
    {
        for (var attempt = 0; ; attempt++)
        {
            if (process is null) Start();
            else if (process.HasExited) { Retire(); Start(); }
            var writer = input ?? throw new IOException(Loc.Text("EXIF 导出进程意外中断，未确认写入结果。"));
            var reader = output ?? throw new IOException(Loc.Text("EXIF 导出进程意外中断，未确认写入结果。"));
            var seq = ++sequence;
            var seqText = seq.ToString(CultureInfo.InvariantCulture);
            lock (StderrGate) StderrTail.Clear();
            try
            {
                writer.WriteLine("-charset"); writer.WriteLine("filename=utf8");
                foreach (var line in lines) writer.WriteLine(line);
                writer.WriteLine("-echo3"); writer.WriteLine($"RC${{status}}E{seqText}");
                writer.WriteLine($"-execute{seqText}");
                writer.Flush();
            }
            catch (Exception ex)
            {
                Retire();
                if (attempt == 0) continue;
                throw new IOException(Loc.Text("EXIF 导出进程意外中断，未确认写入结果。") + StderrDetail(), ex);
            }
            var result = new List<string>();
            int? exitCode = null;
            var eof = false;
            try
            {
                while (true)
                {
                    var line = ReadLine(reader);
                    if (line is null) { eof = true; break; }
                    if (line == $"{{ready{seqText}}}") break;
                    var match = ReturnCode.Match(line);
                    if (match.Success && match.Groups[2].Value == seqText)
                        exitCode = int.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture);
                    else result.Add(line);
                }
            }
            catch (Exception ex)
            {
                Retire();
                if (ex is IOException) throw;
                throw new IOException(Loc.Text("EXIF 导出进程意外中断，未确认写入结果。") + StderrDetail(), ex);
            }
            if (eof)
            {
                Retire();
                if (attempt == 0) continue;
                throw new IOException(Loc.Text("EXIF 导出进程意外中断，未确认写入结果。") + StderrDetail());
            }
            if (exitCode is { } code && code != 0)
            {
                throw new IOException(Loc.Text("写入 EXIF 失败：") + FailureDetail(code));
            }
            return string.Join('\n', result);
        }
    }

    private static string StderrDetail()
    {
        Thread.Sleep(50);
        string stderr;
        lock (StderrGate) stderr = StderrTail.ToString().Trim();
        return stderr.Length == 0 ? string.Empty : " " + stderr;
    }

    private static string FailureDetail(int code)
    {
        Thread.Sleep(100);
        string stderr;
        lock (StderrGate) stderr = StderrTail.ToString().Trim();
        return stderr.Length > 0 ? stderr : string.Format(Loc.Text("退出码 {0}。"), code);
    }

    private static string? ReadLine(StreamReader reader)
    {
        var line = Task.Run(reader.ReadLine);
        if (!line.Wait(CommandTimeoutMilliseconds))
        {
            Retire();
            throw new IOException(Loc.Text("写入 EXIF 超时，未保存导出结果。"));
        }
        if (line.IsFaulted) throw line.Exception!.GetBaseException();
        return line.Result;
    }

    private static void Start()
    {
        var launcher = LauncherForTests;
        var start = CreateStartInfo("-config", "", "-stay_open", "True", "-@", "-");
        try
        {
            process = launcher?.Invoke(start) ?? Process.Start(start) ?? throw new IOException(Loc.Text("无法启动 EXIF 导出组件。"));
        }
        catch (Exception ex)
        {
            process = null; input = null; output = null;
            throw new StartupFailedException(ex);
        }
        var error = process.StandardError;
        lock (StderrGate) StderrTail.Clear();
        _ = Task.Run(() =>
        {
            try { while (error.ReadLine() is { } reported) lock (StderrGate) { if (StderrTail.Length < 65_536) StderrTail.AppendLine(reported); } }
            catch { }
        });
        input = process.StandardInput;
        output = process.StandardOutput;
        sequence = 0;
    }

    private static void Retire()
    {
        var current = process;
        process = null;
        try { input?.WriteLine("-stay_open"); input?.WriteLine("False"); input?.WriteLine("-execute"); } catch { }
        try { input?.Close(); } catch { }
        input = null; output = null;
        if (current is null) return;
        try
        {
            if (!current.WaitForExit(250)) current.Kill(entireProcessTree: true);
            current.WaitForExit(1000);
        }
        catch { }
        try { current.Dispose(); } catch { }
    }

    internal static void RetireForTests() { lock (Gate) Retire(); }

    internal static int? ActiveProcessIdForTests
    {
        get { lock (Gate) return process is { HasExited: false } active ? active.Id : null; }
    }

    private static string RunSingleShot(string[] lines, Exception startupFailure)
    {
        var launcher = LauncherForTests;
        var start = CreateStartInfo("-config", "", "-charset", "filename=utf8", "-@", "-");
        Process started;
        try
        {
            started = launcher?.Invoke(start) ?? Process.Start(start) ?? throw new IOException(Loc.Text("无法启动 EXIF 导出组件。"));
        }
        catch (Exception ex)
        {
            throw new IOException(Loc.Text("无法启动 EXIF 导出组件。"), new AggregateException(startupFailure, ex));
        }
        using var oneShot = started;
        var stdout = oneShot.StandardOutput.ReadToEndAsync();
        var stderr = oneShot.StandardError.ReadToEndAsync();
        foreach (var line in lines) oneShot.StandardInput.WriteLine(line);
        oneShot.StandardInput.Close();
        if (!oneShot.WaitForExit(CommandTimeoutMilliseconds))
        {
            oneShot.Kill(entireProcessTree: true);
            oneShot.WaitForExit();
            throw new IOException(Loc.Text("写入 EXIF 超时，未保存导出结果。"));
        }
        var error = stderr.GetAwaiter().GetResult();
        var result = stdout.GetAwaiter().GetResult();
        if (oneShot.ExitCode != 0) throw new IOException(Loc.Text("写入 EXIF 失败：") + error.Trim());
        return result;
    }
}
