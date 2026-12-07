using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

namespace E1Flasher
{
    public sealed class FlasherEngine : IFlasherHost
    {
        private readonly object _hardwareGate = new object();
        private string _lastBackupDirectory, _lastDdrPath, _lastUsbplugPath;

        private static string ExecutableDirectory { get { return AppDomain.CurrentDomain.BaseDirectory; } }

        private static string FindUsbplug(string inputDirectory)
        {
            foreach (string directory in new string[] { inputDirectory, ExecutableDirectory })
            {
                if (string.IsNullOrWhiteSpace(directory) || !Directory.Exists(directory)) continue;
                foreach (string name in new string[] { "usbplug.bin", "rk3308_472_usbplug_nolimit.bin" })
                {
                    string path = Path.Combine(directory, name);
                    if (File.Exists(path)) return Path.GetFullPath(path);
                }
                string[] candidates = Directory.GetFiles(directory, "rk3308_usbplug*.bin");
                if (candidates.Length == 1) return Path.GetFullPath(candidates[0]);
                if (candidates.Length > 1)
                    throw new IOException("Multiple usbplug files; select the intended 0x0472 file explicitly");
            }
            return null;
        }

        private byte[] ResolveDdr(DdrSourceKind kind, string explicitPath, string inputDirectory, string planPath, Logger log)
        {
            if (kind != DdrSourceKind.StockExtractedV129 && kind != DdrSourceKind.ExternalDownloaded)
                throw new ArgumentException("Unknown DDR source");
            string path = explicitPath;
            if (kind == DdrSourceKind.ExternalDownloaded)
                path = DdrSelection.Select(true, null, explicitPath);
            else if (string.IsNullOrWhiteSpace(path))
            {
                path = DdrSelection.FindStock(ExecutableDirectory, inputDirectory, _lastBackupDirectory);
                if (path == null && !string.IsNullOrWhiteSpace(planPath)) path = planPath;
            }
            if (string.IsNullOrWhiteSpace(path)) return null;
            _lastDdrPath = Path.GetFullPath(path);
            log.Info("DDR source: " + kind);
            return DdrSelection.ReadRamFile(_lastDdrPath, log);
        }

        private byte[] ResolveUsbplug(string explicitPath, string inputDirectory, string planPath, Logger log)
        {
            string path = explicitPath;
            if (string.IsNullOrWhiteSpace(path)) path = planPath;
            if (string.IsNullOrWhiteSpace(path)) path = FindUsbplug(inputDirectory);
            if (string.IsNullOrWhiteSpace(path)) return null;
            _lastUsbplugPath = Path.GetFullPath(path);
            return DdrSelection.ReadRamFile(_lastUsbplugPath, log);
        }

        public DeviceInfo DetectDevice()
        {
            using (Logger log = new Logger(null)) return DetectDevice(null, null, log);
        }

        internal DeviceInfo DetectDevice(string ddrPath, string usbplugPath, Logger log)
        {
            lock (_hardwareGate)
            {
                string path = RockUsb.Find(null);
                if (path == null) return new DeviceInfo { Connected = false, Mode = "未连接", SplStatus = "未读取" };
                bool stockLoader = path.ToLowerInvariant().Contains("pid_330d");
                DeviceInfo info = new DeviceInfo {
                    Connected = true, DevicePath = path,
                    HardwareId = "USB\\VID_2207&PID_" + (stockLoader ? "330D" : "330E"),
                    Mode = stockLoader ? "Loader" : "Maskrom / RAM Loader"
                };
                RockusbDevice device = null;
                try
                {
                    device = new RockusbDevice(path); device.Open(false);
                    bool readable = false;
                    if (device.PipesOpen)
                    {
                        try { device.TestUnitReady(2500); readable = true; }
                        catch (IOException) { }
                        catch (TimeoutException) { }
                    }
                    if (!readable)
                    {
                        device.Dispose(); device = null;
                        string ddr = ddrPath ?? _lastDdrPath ??
                            DdrSelection.FindStock(ExecutableDirectory, null, _lastBackupDirectory);
                        string plug = usbplugPath ?? _lastUsbplugPath ?? FindUsbplug(null);
                        if (string.IsNullOrWhiteSpace(ddr) || string.IsNullOrWhiteSpace(plug))
                        {
                            info.Mode = stockLoader ? "Loader (传输未就绪)" : "Maskrom";
                            info.SplStatus = "未读取：裸 Maskrom 需 DDR (0x0471) + usbplug (0x0472) 才能访问 eMMC";
                            return info;
                        }
                        device = RockUsb.Connect(DdrSelection.ReadRamFile(ddr, log),
                            DdrSelection.ReadRamFile(plug, log), log, false, true);
                    }
                    device.CheckExactCapacity(log);
                    info.DevicePath = device.DevicePath;
                    info.Mode = device.DevicePath.ToLowerInvariant().Contains("pid_330d") ? "Loader" : "RAM Loader";
                    SplInfo spl = IdB.FindSpl(RockUsb.ReadRegion(device, 64, 0x2000 - 64), 64);
                    info.SplSha256 = spl.Sha256;
                    info.SplStatus = string.Format(CultureInfo.InvariantCulture,
                        "已读取 IDB LBA {0}；SPL LBA {1}..{2}（原始扇区 SHA-256）", spl.IdBLba, spl.Start, spl.Start + spl.Sectors - 1);
                }
                catch (IOException ex) { info.SplStatus = "读取失败：" + ex.Message; }
                catch (TimeoutException ex) { info.SplStatus = "读取超时：" + ex.Message; }
                finally { if (device != null) device.Dispose(); }
                return info;
            }
        }

        public void StartBackup(BackupOptions opt, Action<int, string, double> onProgress, Action<string> onLog, Action<bool, string> onDone)
        {
            if (opt == null) throw new ArgumentNullException("opt");
            BackupOptions snapshot = new BackupOptions { OutputDir = opt.OutputDir, IncludeUserdata = opt.IncludeUserdata,
                IncludeSdcard = opt.IncludeSdcard, DdrSource = opt.DdrSource, CustomDdrPath = opt.CustomDdrPath, UsbPlugPath = opt.UsbPlugPath };
            StartOperation("backup", onLog, onDone, delegate(Logger log) {
                Backup(snapshot, onProgress, log);
                return "原厂备份完成：" + Path.GetFullPath(snapshot.OutputDir) + "；已生成 SHA256SUMS.txt 与 restore.json。";
            });
        }

        public void StartFlash(FlashOptions opt, Action<int, string, double> onProgress, Action<string> onLog, Action<bool, string> onDone)
        {
            if (opt == null) throw new ArgumentNullException("opt");
            FlashOptions snapshot = new FlashOptions { InputKind = opt.InputKind, PlanOrImagePath = opt.PlanOrImagePath,
                SingleTargetLba = opt.SingleTargetLba, ProtectIdb = opt.ProtectIdb, SkipIdbIfSplMatches = opt.SkipIdbIfSplMatches,
                DdrSource = opt.DdrSource, CustomDdrPath = opt.CustomDdrPath, UsbPlugPath = opt.UsbPlugPath };
            StartOperation("flash", onLog, onDone, delegate(Logger log) {
                Flash(snapshot, false, onProgress, log);
                return "全部计划区域已写入或确认一致后跳过，完整 SHA-256 校验通过；请拔 USB 并手动开机。";
            });
        }

        private static void StartOperation(string name, Action<string> onLog, Action<bool, string> onDone, Func<Logger, string> work)
        {
            ThreadPool.QueueUserWorkItem(delegate {
                bool success = false; string summary;
                try
                {
                    string directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "E1Flasher", "logs");
                    Directory.CreateDirectory(directory);
                    string path = Path.Combine(directory, name + "-" + DateTime.Now.ToString("yyyyMMdd-HHmmss-fff", CultureInfo.InvariantCulture) + "-" + Guid.NewGuid().ToString("N") + ".log");
                    using (StreamWriter writer = new StreamWriter(path, false, new UTF8Encoding(false)))
                    using (Logger log = new Logger(delegate(string line) {
                        writer.WriteLine(line); writer.Flush();
                        if (onLog != null) onLog(line);
                    }))
                    {
                        log.Info("Log file: " + path);
                        summary = work(log); success = true;
                    }
                }
                catch (Exception ex) { summary = ex.Message; if (onLog != null) onLog("FATAL: " + summary); }
                if (onDone != null) onDone(success, summary);
            });
        }

        internal void Backup(BackupOptions opt, Action<int, string, double> onProgress, Logger log)
        {
            lock (_hardwareGate)
            {
                if (string.IsNullOrWhiteSpace(opt.OutputDir)) throw new ArgumentException("Backup requires an output directory");
                byte[] ddr = ResolveDdr(opt.DdrSource, opt.CustomDdrPath, opt.OutputDir, null, log);
                byte[] plug = ResolveUsbplug(opt.UsbPlugPath, null, null, log);
                try { EngineCore.Backup(opt.OutputDir, opt.IncludeUserdata, opt.IncludeSdcard, ddr, plug, log, onProgress); }
                finally
                {
                    if (File.Exists(Path.Combine(opt.OutputDir, "ddr_stock_v129.bin")))
                        _lastBackupDirectory = Path.GetFullPath(opt.OutputDir);
                }
            }
        }

        internal void Flash(FlashOptions opt, bool dryRun, Action<int, string, double> onProgress, Logger log)
        {
            lock (_hardwareGate)
            {
                if (opt.InputKind != FlashInputKind.PlanJson && opt.InputKind != FlashInputKind.SingleImageOrKloader)
                    throw new ArgumentException("Unknown flash input kind");
                using (FlashPlan plan = opt.InputKind == FlashInputKind.PlanJson
                    ? FlashPlan.Load(Path.GetFullPath(opt.PlanOrImagePath), !opt.ProtectIdb, log, opt.SkipIdbIfSplMatches)
                    : FlashPlan.Single(opt.PlanOrImagePath, opt.SingleTargetLba, 0, false, !opt.ProtectIdb, log, opt.SkipIdbIfSplMatches))
                {
                    if (dryRun)
                    {
                        log.Info("DRY-RUN PASSED: source preflight only; live SPL/IDB comparison deferred. No USB enumeration, upload, reset or writes.");
                        return;
                    }
                    if (!opt.ProtectIdb) log.Info("WARNING: explicit IDB update permission is enabled for this operation");
                    string inputDirectory = Path.GetDirectoryName(Path.GetFullPath(opt.PlanOrImagePath));
                    byte[] ddr = ResolveDdr(opt.DdrSource, opt.CustomDdrPath, inputDirectory, plan.DdrPath, log);
                    byte[] plug = ResolveUsbplug(opt.UsbPlugPath, inputDirectory, plan.UsbplugPath, log);
                    EngineCore.Flash(plan, ddr, plug, !opt.ProtectIdb, log, onProgress, opt.SkipIdbIfSplMatches);
                }
            }
        }

        public string ResolveDefaultAdbPath()
        {
            foreach (string path in new string[] {
                Path.Combine(ExecutableDirectory, "adb.exe"), Path.Combine(ExecutableDirectory, "adb", "adb.exe"), @"C:\platform-tools\adb.exe" })
                if (File.Exists(path)) return path;
            foreach (string entry in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(Path.PathSeparator))
            {
                string directory = entry.Trim().Trim('"');
                if (directory.Length == 0) continue;
                string path = Path.Combine(directory, "adb.exe");
                if (File.Exists(path)) return Path.GetFullPath(path);
            }
            return null;
        }

        internal static string QuoteArgument(string value)
        {
            StringBuilder result = new StringBuilder("\""); int slashes = 0;
            foreach (char c in value)
            {
                if (c == '\\') { slashes++; continue; }
                result.Append('\\', c == '"' ? slashes * 2 + 1 : slashes);
                result.Append(c); slashes = 0;
            }
            result.Append('\\', slashes * 2); result.Append('"'); return result.ToString();
        }

        internal int RunAdb(string adbPath, string args, Action<string> onOutput)
        {
            if (string.IsNullOrWhiteSpace(adbPath) || !File.Exists(adbPath))
                throw new FileNotFoundException("adb.exe not found; download Google platform-tools or select its path", adbPath);
            ProcessStartInfo start = new ProcessStartInfo(Path.GetFullPath(adbPath), args);
            start.UseShellExecute = false; start.CreateNoWindow = true;
            start.RedirectStandardOutput = true; start.RedirectStandardError = true;
            start.StandardOutputEncoding = Encoding.UTF8; start.StandardErrorEncoding = Encoding.UTF8;
            using (Process process = new Process())
            {
                process.StartInfo = start;
                process.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null && onOutput != null) onOutput(e.Data); };
                process.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null && onOutput != null) onOutput("[stderr] " + e.Data); };
                process.Start(); process.BeginOutputReadLine(); process.BeginErrorReadLine(); process.WaitForExit();
                return process.ExitCode;
            }
        }

        public void RunAdbCommand(string adbPath, string args, Action<string> onOutput, Action<int> onExit)
        {
            ThreadPool.QueueUserWorkItem(delegate {
                int exitCode;
                try { exitCode = RunAdb(adbPath, args, onOutput); }
                catch (Exception ex) { exitCode = 2; if (onOutput != null) onOutput("FATAL: " + ex.Message); }
                if (onExit != null) onExit(exitCode);
            });
        }

        public void OpenAdbShellWindow(string adbPath)
        {
            if (string.IsNullOrWhiteSpace(adbPath) || !File.Exists(adbPath))
                throw new FileNotFoundException("Select a valid adb.exe", adbPath);
            // Launch adb directly, not through cmd.exe; spaces/metacharacters in the path remain literal.
            ProcessStartInfo start = new ProcessStartInfo(Path.GetFullPath(adbPath), "shell");
            start.UseShellExecute = true; start.WindowStyle = ProcessWindowStyle.Normal;
            Process process = Process.Start(start);
            if (process != null) process.Dispose();
        }

        public void OpenUrl(string url)
        {
            Uri uri;
            if (!Uri.TryCreate(url, UriKind.Absolute, out uri) || (uri.Scheme != Uri.UriSchemeHttps && uri.Scheme != Uri.UriSchemeHttp))
                throw new ArgumentException("Expected an HTTP(S) download URL");
            Process process = Process.Start(new ProcessStartInfo(uri.AbsoluteUri) { UseShellExecute = true });
            if (process != null) process.Dispose();
        }
    }

    internal static class EngineCore
    {
        private static string SafeName(string name)
        {
            if (string.IsNullOrWhiteSpace(name)) throw new InvalidDataException("GPT partition has an empty name");
            foreach (char c in Path.GetInvalidFileNameChars())
                if (name.IndexOf(c) >= 0) throw new InvalidDataException("GPT partition name is not a valid file name: " + name);
            return name;
        }

        private static Action<string, ulong, ulong, double> Progress(
            Action<int, string, double> callback, ulong completed, ulong total)
        {
            return delegate(string phase, ulong done, ulong regionTotal, double speed)
            {
                if (callback != null)
                    callback((int)Math.Min(100UL, total == 0 ? 0 : (completed + done) * 100 / total),
                        string.Format(CultureInfo.InvariantCulture, "{0} · 分区 {1:F1}%", phase, done * 100.0 / regionTotal), speed);
            };
        }

        private static string SaveRange(RockusbDevice device, string path, ulong start, ulong sectors,
            Logger log, Action<string, ulong, ulong, double> progress)
        {
            byte[] buffer = new byte[65536];
            Stopwatch timer = Stopwatch.StartNew();
            long last = 0;
            using (FileStream file = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None, buffer.Length))
            using (SHA256 sha = SHA256.Create())
            {
                for (ulong done = 0; done < sectors; )
                {
                    ushort count = (ushort)Math.Min(128UL, sectors - done);
                    device.ReadLba(checked((uint)(start + done)), count, buffer, 15000);
                    file.Write(buffer, 0, count * 512);
                    sha.TransformBlock(buffer, 0, count * 512, buffer, 0);
                    done += count;
                    if (timer.ElapsedMilliseconds - last >= 200 || done == sectors)
                    {
                        last = timer.ElapsedMilliseconds;
                        if (progress != null) progress("BACKUP " + Path.GetFileName(path), done, sectors,
                            done * 512.0 / 1048576 / Math.Max(timer.Elapsed.TotalSeconds, 0.001));
                    }
                }
                sha.TransformFinalBlock(new byte[0], 0, 0);
                string hash = FlashPlan.Hex(sha.Hash);
                log.Info("BACKUP " + Path.GetFileName(path) + " sectors=" + sectors + " SHA256=" + hash);
                return hash;
            }
        }

        private static void Sum(StreamWriter sums, string name, string hash)
        {
            sums.WriteLine(hash + "  " + name); sums.Flush();
        }

        private static void SaveBytes(string dir, string name, byte[] bytes, StreamWriter sums)
        {
            using (FileStream file = new FileStream(Path.Combine(dir, name), FileMode.CreateNew, FileAccess.Write, FileShare.None))
                file.Write(bytes, 0, bytes.Length);
            Sum(sums, name, FlashPlan.HexHash(bytes));
        }

        private static Dictionary<string, object> PlanRow(string name, string kind, string file,
            ulong lba, ulong sectors, string hash, bool allowTrust)
        {
            return new Dictionary<string, object> {
                { "name", name }, { "kind", kind }, { "image", file },
                { "start_lba", lba.ToString(CultureInfo.InvariantCulture) },
                { "sectors", sectors.ToString(CultureInfo.InvariantCulture) },
                { "sha256", hash }, { "allow_trust", allowTrust }
            };
        }

        public static void Backup(string outputDirectory, bool includeUserdata, bool includeSdcard,
            byte[] bootstrapDdr, byte[] usbplug, Logger log, Action<int, string, double> onProgress)
        {
            string dir = Path.GetFullPath(outputDirectory);
            Directory.CreateDirectory(dir);
            List<object> restore = new List<object>();
            RockusbDevice device = null;
            using (StreamWriter sums = new StreamWriter(new FileStream(Path.Combine(dir, "SHA256SUMS.txt"),
                FileMode.CreateNew, FileAccess.Write, FileShare.Read), new UTF8Encoding(false)))
            {
                try
                {
                    device = RockUsb.Connect(bootstrapDdr, usbplug, log, false, true);
                    string headName = "00_head_4MiB_mbr_gpt_idb.bin";
                    Sum(sums, headName, SaveRange(device, Path.Combine(dir, headName), 0, 8192, log, Progress(onProgress, 0, 0)));
                    byte[] head = File.ReadAllBytes(Path.Combine(dir, headName));
                    uint idbLba;
                    byte[] extractedDdr = IdB.ExtractStockDdr(head, out idbLba);
                    SaveBytes(dir, "ddr_stock_v129.bin", extractedDdr, sums);
                    log.Info("Extracted this device's DDR: IDB LBA=" + idbLba + ", DDR LBA=" + (idbLba + 4) +
                        ", bytes=" + extractedDdr.Length + ", SHA256=" + FlashPlan.HexHash(extractedDdr));
                    if (FlashPlan.HexHash(extractedDdr) != "6f926833f8978fd1512545b43d09a1145a2a6ee6d7851351526480277dc5ec6d")
                        log.Info("本机提取 DDR 与已验证 V1.29 参考哈希不同；保留本机原始内容。");

                    byte[] primary = new byte[34 * 512]; Buffer.BlockCopy(head, 0, primary, 0, primary.Length);
                    SaveBytes(dir, "gpt_primary.img", primary, sums);
                    List<Partition> partitions = Gpt.Parse(primary), selected = new List<Partition>();
                    HashSet<string> names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                    ulong total = 8192 + 33;
                    foreach (Partition partition in partitions)
                    {
                        if ((!includeUserdata && partition.Name.Equals("userdata", StringComparison.OrdinalIgnoreCase)) ||
                            (!includeSdcard && partition.Name.Equals("sdcard", StringComparison.OrdinalIgnoreCase)))
                        { log.Info("SKIPPED optional partition " + partition.Name); continue; }
                        string name = SafeName(partition.Name);
                        if (!names.Add(name)) throw new InvalidDataException("Duplicate GPT partition name: " + name);
                        selected.Add(partition); total += partition.Sectors;
                    }
                    if (device.DevicePath.ToLowerInvariant().Contains("pid_330d"))
                    {
                        if (usbplug == null)
                            throw new FileNotFoundException("已保存 IDB、GPT 和本机 DDR。完整分区提取需 0x0472 usbplug；请在刷入页选择或放到程序同目录，换新保存目录重试。");
                        device.Dispose(); device = null;
                        device = RockUsb.Connect(extractedDdr, usbplug, log, false, false);
                    }
                    ulong completed = 8192;
                    string backupName = "gpt_backup.img";
                    string backupHash = SaveRange(device, Path.Combine(dir, backupName), Safety.BackupStart, 33,
                        log, Progress(onProgress, completed, total));
                    Sum(sums, backupName, backupHash); completed += 33;
                    byte[] backup = File.ReadAllBytes(Path.Combine(dir, backupName));
                    Gpt.Validate(backup, false); Gpt.ValidatePair(primary, backup);
                    foreach (Partition partition in selected)
                    {
                        string file = SafeName(partition.Name) + ".img";
                        string hash = SaveRange(device, Path.Combine(dir, file), partition.Start, partition.Sectors,
                            log, Progress(onProgress, completed, total));
                        Sum(sums, file, hash); completed += partition.Sectors;
                        restore.Add(PlanRow(partition.Name, "partition", file, partition.Start, partition.Sectors, hash,
                            Safety.Overlaps(partition.Start, partition.Sectors, 0x3000, 0x3FFF)));
                    }
                    restore.Add(PlanRow("backup_gpt", "gpt_backup", backupName, Safety.BackupStart, 33, backupHash, false));
                    restore.Add(PlanRow("primary_gpt", "gpt_primary", "gpt_primary.img", 0, 34, FlashPlan.HexHash(primary), false));
                    Dictionary<string, object> plan = new Dictionary<string, object> {
                        { "version", 1 }, { "total_sectors", Safety.TotalSectors.ToString(CultureInfo.InvariantCulture) },
                        { "description", "本机原厂备份恢复；保留 IDB。未勾选的 userdata/sdcard 不包含在备份中。" },
                        { "ddr", "ddr_stock_v129.bin" }, { "entries", restore.ToArray() }
                    };
                    SaveBytes(dir, "restore.json", Encoding.UTF8.GetBytes(new JavaScriptSerializer().Serialize(plan)), sums);
                    if (onProgress != null) onProgress(100, "原厂备份完成 · 分区 100.0%", 0);
                    log.Info("Backup complete. SHA256SUMS.txt and restore.json generated; IDB was read only. Unselected userdata/sdcard are not recoverable from this backup.");
                }
                finally { if (device != null) device.Dispose(); }
            }
        }

        public static void Flash(FlashPlan plan, byte[] ddr, byte[] usbplug, bool idbUnlocked, Logger log,
            Action<int, string, double> onProgress, bool skipIdbIfCurrent)
        {
            ulong total = 0, completed = 0;
            foreach (Entry entry in plan.Entries) total += entry.Sectors * 2;
            using (RockusbDevice device = RockUsb.Connect(ddr, usbplug, log, idbUnlocked, false))
            {
                // Resolve EVERY protected IDB candidate before the first write, even if it appears last in JSON.
                foreach (Entry entry in plan.Entries)
                {
                    entry.SkipWrite = false;
                    if (!Safety.Overlaps(entry.Start, entry.Sectors, 34, 0x1FFF)) continue;
                    if (skipIdbIfCurrent && Safety.IsIdbRange(entry.Start, entry.Sectors))
                    {
                        byte[] expected = new byte[checked((int)(entry.Sectors * 512))];
                        FlashPlan.ReadImage(entry, 0, expected, expected.Length);
                        byte[] actual = RockUsb.ReadRegion(device, checked((uint)entry.Start), entry.Sectors);
                        string expectedHash = FlashPlan.HexHash(expected), actualHash = FlashPlan.HexHash(actual);
                        log.Info("IDB exact-range SHA256 expected=" + expectedHash + " live=" + actualHash);
                        try
                        {
                            SplInfo targetSpl = IdB.FindSpl(expected, checked((uint)entry.Start));
                            SplInfo liveSpl = IdB.FindSpl(actual, checked((uint)entry.Start));
                            entry.SkipWrite = IdB.ShouldSkip(true, true, targetSpl.Sha256, liveSpl.Sha256);
                            log.Info("SPL raw-sector SHA256 target=" + targetSpl.Sha256 + " live=" + liveSpl.Sha256);
                        }
                        catch (InvalidDataException)
                        {
                            entry.SkipWrite = IdB.ShouldSkip(true, true, expectedHash, actualHash);
                            log.Info("SPL header not recognized in this image; only an exact whole-IDB target match permits skipping.");
                        }
                        if (entry.SkipWrite)
                            log.Info("SKIPPED IDB WRITE " + entry.Name + ": requested SPL/IDB match policy satisfied; no IDB write sent (existing DDR/header retained).");
                    }
                    if (!entry.SkipWrite) Safety.CheckRange(entry.Start, entry.Sectors, entry.Kind, entry.AllowTrust, true, idbUnlocked);
                }
                foreach (Entry entry in plan.Entries)
                {
                    if (entry.SkipWrite)
                    {
                        completed += entry.Sectors * 2;
                        if (onProgress != null) onProgress((int)(completed * 100 / total), "SKIPPED IDB " + entry.Name + " · 分区 100.0%", 0);
                        continue;
                    }
                    RockUsb.WriteEntry(device, entry, log, Progress(onProgress, completed, total)); completed += entry.Sectors;
                    RockUsb.VerifyEntry(device, entry, log, Progress(onProgress, completed, total)); completed += entry.Sectors;
                }
            }
            if (onProgress != null) onProgress(100, "全部写入并完整 SHA-256 回读校验通过 · 分区 100.0%", 0);
            log.Info("All written sectors verified (including zero padding); skipped IDB entries passed the requested SPL/IDB match policy. No reboot sent; unplug and power on manually.");
        }
    }
}
