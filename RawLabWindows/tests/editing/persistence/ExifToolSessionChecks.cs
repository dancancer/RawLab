using System.Diagnostics;
using System.Reflection;
using RawLab.Windows;
using RawLab.Windows.Tests;

internal static class ExifToolSessionChecks
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    internal static void StubMain(string[] args)
    {
        var marker = args.Length > 1 ? args[1] : "exif-stub-calls.log";
        var pid = Environment.ProcessId.ToString();
        var pending = new List<string>();
        string? line;
        while ((line = Console.In.ReadLine()) != null)
        {
            if (!line.StartsWith("-execute", StringComparison.Ordinal)) { pending.Add(line); continue; }
            var seq = line["-execute".Length..];
            var code = pending.Contains("-fake-fail") ? 3 : 0;
            var sleep = pending.FirstOrDefault(p => p.StartsWith("-fake-sleep=", StringComparison.Ordinal)) is { } delay
                ? int.Parse(delay["-fake-sleep=".Length..], System.Globalization.CultureInfo.InvariantCulture) : 0;
            var die = pending.Contains("-fake-die");
            File.AppendAllText(marker, $"CMD {pid}{Environment.NewLine}");
            if (pending.Contains("-fake-out")) Console.Out.WriteLine("OUTLINE");
            if (sleep > 0) Thread.Sleep(sleep);
            if (code != 0) Console.Error.WriteLine("stub warning");
            var echoIndex = pending.IndexOf("-echo3");
            if (echoIndex >= 0 && echoIndex + 1 < pending.Count)
                Console.Out.WriteLine(pending[echoIndex + 1].Replace("${status}",
                    code.ToString(System.Globalization.CultureInfo.InvariantCulture)));
            Console.Out.WriteLine($"{{ready{seq}}}");
            Console.Out.Flush();
            pending.Clear();
            if (die) Environment.Exit(9);
        }
        if (pending.Count > 0)
        {
            var code = pending.Contains("-fake-fail") ? 3 : 0;
            File.AppendAllText(marker, $"ONESHOT {pid}{Environment.NewLine}");
            if (pending.Contains("-fake-out")) Console.Out.WriteLine("OUTLINE");
            if (code != 0) Console.Error.WriteLine("stub warning");
            Console.Out.Flush();
            Environment.Exit(code);
        }
        Environment.Exit(0);
    }

    private static List<string> SessionPids(string marker) =>
        File.ReadAllLines(marker).Where(l => l.StartsWith("CMD ", StringComparison.Ordinal))
            .Select(l => l[4..]).ToList();

    internal static void Run()
    {
        var directory = Path.Combine(Path.GetTempPath(), "rawlab-exif-session-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(directory);
        var marker = Path.Combine(directory, "calls.log");
        try
        {
            var probeRoot = Path.Combine(directory, "probe-base");
            var probeFilesDir = Path.Combine(probeRoot, "ExifTool", "exiftool_files");
            Directory.CreateDirectory(probeFilesDir);
            ExifToolSession.RetireForTests();
            ExifToolSession.LauncherForTests = null;
            ExifToolSession.BaseDirectoryForTests = probeRoot;
            try
            {
                var missingBoth = false;
                try { ExifToolSession.ExecutablePath(); } catch (OutputWriteException) { missingBoth = true; }
                Check(missingBoth, "ExecutablePath rejects missing perl.exe and exiftool.pl");

                File.WriteAllText(Path.Combine(probeFilesDir, "perl.exe"), string.Empty);
                var missingScript = false;
                try { ExifToolSession.ExecutablePath(); } catch (OutputWriteException) { missingScript = true; }
                Check(missingScript, "ExecutablePath rejects missing exiftool.pl");

                File.Delete(Path.Combine(probeFilesDir, "perl.exe"));
                File.WriteAllText(Path.Combine(probeFilesDir, "exiftool.pl"), string.Empty);
                var missingPerl = false;
                try { ExifToolSession.ExecutablePath(); } catch (OutputWriteException) { missingPerl = true; }
                Check(missingPerl, "ExecutablePath rejects missing perl.exe");

                File.WriteAllText(Path.Combine(probeFilesDir, "perl.exe"), string.Empty);
                Check(string.Equals(ExifToolSession.ExecutablePath(), Path.Combine(probeFilesDir, "perl.exe"), StringComparison.OrdinalIgnoreCase),
                    "ExecutablePath returns ExifTool\\exiftool_files\\perl.exe when both files exist");
            }
            finally
            {
                ExifToolSession.BaseDirectoryForTests = null;
            }

            List<string>? captured = null;
            string? capturedFileName = null;
            string? capturedWorkingDirectory = null;
            var failNextStartup = false;
            Process Launch(ProcessStartInfo start)
            {
                captured = start.ArgumentList.ToList();
                capturedFileName = start.FileName;
                capturedWorkingDirectory = start.WorkingDirectory;
                var sessionMode = start.ArgumentList.Contains("-stay_open");
                if (sessionMode && failNextStartup) throw new IOException("stub refuses session start");
                var stubStart = RawLab.Windows.Tests.IsolatedChildRunner.CreateStartInfo(
                    sessionMode ? ["--exif-stub", marker, "-stay_open"] : ["--exif-stub", marker]);
                start.FileName = stubStart.FileName;
                start.WorkingDirectory = stubStart.WorkingDirectory;
                start.ArgumentList.Clear();
                foreach (var arg in stubStart.ArgumentList) start.ArgumentList.Add(arg);
                var spawned = new Process { StartInfo = start };
                if (!spawned.Start()) throw new IOException("stub did not start");
                return spawned;
            }
            ExifToolSession.RetireForTests();
            ExifToolSession.LauncherForTests = Launch;
            try
            {
                var expectedFilesDir = Path.Combine(AppContext.BaseDirectory, "ExifTool", "exiftool_files");
                var expectedPerl = Path.Combine(expectedFilesDir, "perl.exe");

                failNextStartup = true;
                Check(ExifToolSession.Run(["-fake-out"]).Trim() == "OUTLINE",
                    "Session startup failure falls back to a single ExifTool call");
                Check(string.Equals(capturedFileName, expectedPerl, StringComparison.OrdinalIgnoreCase) &&
                    string.Equals(capturedWorkingDirectory, expectedFilesDir, StringComparison.OrdinalIgnoreCase) &&
                    captured != null && captured.Count > 0 && captured[0] == "exiftool.pl",
                    "Single-shot fallback launches perl.exe with relative exiftool.pl in exiftool_files");
                Check(File.ReadAllText(marker).Contains("ONESHOT"),
                    "Fallback actually executed one ExifTool process");
                failNextStartup = false;

                Check(ExifToolSession.Run(["-fake-out"]) == "OUTLINE", "Session command returns its stdout before the ready marker");
                var startArgs = captured;
                Check(string.Equals(capturedFileName, expectedPerl, StringComparison.OrdinalIgnoreCase) &&
                    string.Equals(capturedWorkingDirectory, expectedFilesDir, StringComparison.OrdinalIgnoreCase) &&
                    startArgs != null && startArgs.Count > 0 && startArgs[0] == "exiftool.pl",
                    "stay_open session launches perl.exe with relative exiftool.pl in exiftool_files");
                Check(ExifToolSession.Run(["-plain"]) == string.Empty, "Silent command returns empty result");
                Check(startArgs != null && startArgs.Contains("-config") && startArgs.Contains("") &&
                    startArgs.Contains("-stay_open") && startArgs.Contains("True") &&
                    startArgs.Contains("-@") && startArgs.Contains("-"),
                    "Session starts one stay_open piped ExifTool process");

                var failed = false;
                try { ExifToolSession.Run(["-fake-fail", "-fake-out"]); }
                catch (IOException ex)
                {
                    failed = true;
                    Check(ex.Message.StartsWith(Loc.Text("写入 EXIF 失败："), StringComparison.Ordinal) &&
                        ex.Message.Contains("stub warning"), "Failure message carries ExifTool stderr");
                }
                Check(failed, "Non-zero command status surfaces as a write failure");
                Check(ExifToolSession.Run(["-fake-out"]) == "OUTLINE", "Session survives a failed command");
                var reused = SessionPids(marker);
                Check(reused.Count == 4 && reused.All(pid => pid == reused[0]),
                    "Four commands share one stay_open process without restart");

                ExifToolSession.CommandTimeoutMilliseconds = 200;
                var clock = Stopwatch.StartNew();
                var timedOut = false;
                try { ExifToolSession.Run(["-fake-sleep=10000"]); }
                catch (IOException ex)
                {
                    timedOut = ex.Message == Loc.Text("写入 EXIF 超时，未保存导出结果。");
                }
                clock.Stop();
                // 下一条命令要重新启动进程，机器忙时 200 毫秒不够。
                ExifToolSession.CommandTimeoutMilliseconds = 60_000;
                Check(timedOut && clock.ElapsedMilliseconds < 4000, "Stalled command fails inside the timeout budget instead of hanging");
                Check(ExifToolSession.Run(["-fake-out"]) == "OUTLINE", "Next photo proceeds after the stalled command was killed");
                var afterTimeout = SessionPids(marker);
                Check(afterTimeout.Count == 6 && afterTimeout[^1] != afterTimeout[^2],
                    "Timeout retires the stalled process so the next photo gets a fresh ExifTool");

                Check(ExifToolSession.Run(["-fake-die", "-fake-out"]) == "OUTLINE", "Dying command still returns its acknowledged output");
                Check(ExifToolSession.Run(["-fake-out"]) == "OUTLINE", "Dead session transparently restarts on the next photo");
                var afterDie = SessionPids(marker);
                Check(afterDie.Count == 8 && afterDie[^1] != afterDie[^2],
                    "Mid-life exit is healed by a fresh ExifTool process, not a stuck pipe");

                try
                {
                    ExifToolSession.Run(["-execute"]);
                    Check(false, "-execute inside command arguments was accepted");
                }
                catch (ArgumentException) { Check(true, "-execute inside command arguments is rejected before touching the pipe"); }
            }
            finally
            {
                ExifToolSession.LauncherForTests = null;
                ExifToolSession.CommandTimeoutMilliseconds = 60_000;
                ExifToolSession.RetireForTests();
            }

            var savedPerl5Opt = Environment.GetEnvironmentVariable("PERL5OPT");
            var savedPerl5Lib = Environment.GetEnvironmentVariable("PERL5LIB");
            var savedPerlLib = Environment.GetEnvironmentVariable("PERLLIB");
            var savedPerlUnicode = Environment.GetEnvironmentVariable("PERL_UNICODE");
            var brokenLib = Path.Combine(directory, "broken-perl-lib");
            Directory.CreateDirectory(brokenLib);
            File.WriteAllText(Path.Combine(brokenLib, "strict.pm"), "die 'poisoned PERL5LIB'; 1;\n");
            try
            {
                ExifToolSession.RetireForTests();
                Environment.SetEnvironmentVariable("PERL5OPT", "-MNonExistentRawLabPerlModule");
                Environment.SetEnvironmentVariable("PERL5LIB", brokenLib);
                var samplePng = Path.Combine(directory, "perl-env-probe.png");
                File.WriteAllBytes(samplePng, Convert.FromBase64String(
                    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC"));
                var info = PhotoInfoReader.Read(samplePng);
                Check(info is { DisplayWidth: 1, DisplayHeight: 1 },
                    "Metadata is still read when PERL5OPT and PERL5LIB in the parent environment are broken");
                Check(Environment.GetEnvironmentVariable("PERL5OPT") == "-MNonExistentRawLabPerlModule" &&
                      Environment.GetEnvironmentVariable("PERL5LIB") == brokenLib,
                    "Parent process PERL5OPT and PERL5LIB remain untouched");

                foreach (var (name, value) in new[] { ("PERLLIB", brokenLib), ("PERL_UNICODE", "SDA") })
                {
                    ExifToolSession.RetireForTests();
                    Environment.SetEnvironmentVariable(name, value);
                    Check(PhotoInfoReader.Read(samplePng) is { DisplayWidth: 1, DisplayHeight: 1 },
                        $"Metadata is still read when {name} in the parent environment is broken");
                    Environment.SetEnvironmentVariable(name, null);
                }
            }
            finally
            {
                ExifToolSession.RetireForTests();
                Environment.SetEnvironmentVariable("PERL5OPT", savedPerl5Opt);
                Environment.SetEnvironmentVariable("PERL5LIB", savedPerl5Lib);
                Environment.SetEnvironmentVariable("PERLLIB", savedPerlLib);
                Environment.SetEnvironmentVariable("PERL_UNICODE", savedPerlUnicode);
            }
        }
        finally
        {
            try { Directory.Delete(directory, true); } catch { }
        }
        Console.WriteLine("PASS: ExifTool stay_open session (startup fallback, process reuse, status, timeout recovery)");
    }
}
