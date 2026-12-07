using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

namespace E1Flasher
{
    internal static class Program
    {
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AttachConsole(uint processId);
        [DllImport("kernel32.dll")]
        private static extern IntPtr GetStdHandle(int handle);

        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length == 0)
            {
                Application.EnableVisualStyles();
                Application.SetCompatibleTextRenderingDefault(false);
                Application.Run(new MainForm(new FlasherEngine()));
                return 0;
            }
            // WinExe keeps GUI launch console-free; preserve redirected CLI stdout.
            IntPtr stdout = GetStdHandle(-11);
            if (stdout == IntPtr.Zero || stdout == new IntPtr(-1)) AttachConsole(0xFFFFFFFF);
            // WinExe launched from WSL/redirected PowerShell may have pipe handles but no console
            // code page. Write UTF-8 directly instead of calling SetConsoleOutputCP indirectly.
            StreamWriter output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
            StreamWriter error = new StreamWriter(Console.OpenStandardError(), new UTF8Encoding(false));
            output.AutoFlush = true; error.AutoFlush = true;
            Console.SetOut(output); Console.SetError(error);
            try
            {
                return Cli.Run(Cli.Parse(args), new FlasherEngine());
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine("FATAL: " + ex.Message);
                return 2;
            }
        }
    }

    internal sealed class CliOptions
    {
        public string Command, ExpectedSha256, DdrPath, UsbplugPath;
        public bool DryRun;
        public string[] AdbArguments;
        public readonly BackupOptions Backup = new BackupOptions();
        public readonly FlashOptions Flash = new FlashOptions { ProtectIdb = true };
    }

    internal static class Cli
    {
        public static ulong ParseLba(string value)
        {
            ulong lba;
            bool hex = value.StartsWith("0x", StringComparison.OrdinalIgnoreCase);
            if (!ulong.TryParse(hex ? value.Substring(2) : value, hex ? NumberStyles.AllowHexSpecifier : NumberStyles.None,
                CultureInfo.InvariantCulture, out lba))
                throw new ArgumentException("Invalid unsigned LBA: " + value);
            return lba;
        }

        private static string Value(string[] args, ref int index)
        {
            if (++index >= args.Length || args[index].StartsWith("--", StringComparison.Ordinal))
                throw new ArgumentException("Missing value for " + args[index - 1]);
            return args[index];
        }

        public static CliOptions Parse(string[] args)
        {
            if (args.Length == 0) throw new ArgumentException("A CLI command is required");
            if (args[0] == "--dry-run" || args[0] == "--plan")
            {
                string[] legacy = new string[args.Length + 1]; legacy[0] = "flash";
                Array.Copy(args, 0, legacy, 1, args.Length); args = legacy;
            }
            CliOptions result = new CliOptions();
            result.Command = args[0] == "--self-test" ? "self-test" : args[0];
            if (result.Command == "adb")
            {
                if (args.Length < 2) throw new ArgumentException("Usage: adb <arguments...>");
                result.AdbArguments = new string[args.Length - 1];
                Array.Copy(args, 1, result.AdbArguments, 0, result.AdbArguments.Length);
                return result;
            }
            string[] commands = { "detect", "spl-check", "backup", "flash", "flash-file", "self-test", "help", "--help" };
            if (Array.IndexOf(commands, result.Command) < 0) throw new ArgumentException("Unknown command: " + result.Command);
            HashSet<string> seen = new HashSet<string>(StringComparer.Ordinal);
            bool lbaSpecified = false;
            for (int i = 1; i < args.Length; i++)
            {
                string option = args[i];
                if (!seen.Add(option)) throw new ArgumentException("Duplicate option: " + option);
                if (option == "--ddr" && result.Command != "self-test" && result.Command != "help" && result.Command != "--help")
                    result.DdrPath = Value(args, ref i);
                else if (option == "--usbplug" && result.Command != "self-test" && result.Command != "help" && result.Command != "--help")
                    result.UsbplugPath = Value(args, ref i);
                else if (option == "--out" && result.Command == "backup") result.Backup.OutputDir = Value(args, ref i);
                else if (option == "--include-userdata" && result.Command == "backup") result.Backup.IncludeUserdata = true;
                else if (option == "--include-sdcard" && result.Command == "backup") result.Backup.IncludeSdcard = true;
                else if (option == "--plan" && result.Command == "flash") result.Flash.PlanOrImagePath = Value(args, ref i);
                else if (option == "--file" && result.Command == "flash-file") result.Flash.PlanOrImagePath = Value(args, ref i);
                else if (option == "--lba" && result.Command == "flash-file") { result.Flash.SingleTargetLba = ParseLba(Value(args, ref i)); lbaSpecified = true; }
                else if (option == "--dry-run" && (result.Command == "flash" || result.Command == "flash-file")) result.DryRun = true;
                else if ((option == "--allow-idb-update" || option == "--unlock-idb") && (result.Command == "flash" || result.Command == "flash-file"))
                    result.Flash.ProtectIdb = false;
                else if (option == "--skip-idb-if-current" && (result.Command == "flash" || result.Command == "flash-file"))
                    result.Flash.SkipIdbIfSplMatches = true;
                else if (option == "--expected-sha256" && result.Command == "spl-check")
                {
                    result.ExpectedSha256 = Value(args, ref i);
                    if (result.ExpectedSha256.Length != 64) throw new ArgumentException("Expected SHA256 must have 64 hexadecimal characters");
                    foreach (char c in result.ExpectedSha256)
                        if (!Uri.IsHexDigit(c)) throw new ArgumentException("Expected SHA256 must have 64 hexadecimal characters");
                }
                else throw new ArgumentException("Unknown/inapplicable option for " + result.Command + ": " + option);
            }
            if (result.Command == "backup" && string.IsNullOrWhiteSpace(result.Backup.OutputDir))
                throw new ArgumentException("backup requires --out <directory>");
            if ((result.Command == "flash" || result.Command == "flash-file") && string.IsNullOrWhiteSpace(result.Flash.PlanOrImagePath))
                throw new ArgumentException(result.Command + " requires " + (result.Command == "flash" ? "--plan <json>" : "--file <image>"));
            if (result.Command == "flash-file" && !lbaSpecified) throw new ArgumentException("flash-file requires an explicit --lba <address>");
            DdrSourceKind ddrSource = result.DdrPath == null ? DdrSourceKind.StockExtractedV129 : DdrSourceKind.ExternalDownloaded;
            result.Backup.DdrSource = ddrSource; result.Backup.CustomDdrPath = result.DdrPath; result.Backup.UsbPlugPath = result.UsbplugPath;
            result.Flash.DdrSource = ddrSource; result.Flash.CustomDdrPath = result.DdrPath; result.Flash.UsbPlugPath = result.UsbplugPath;
            result.Flash.InputKind = result.Command == "flash-file" ? FlashInputKind.SingleImageOrKloader : FlashInputKind.PlanJson;
            return result;
        }

        public static int Run(CliOptions options, FlasherEngine engine)
        {
            if (options.Command == "self-test") return SelfTest.Run();
            if (options.Command == "help" || options.Command == "--help")
            {
                Console.WriteLine("E1Flasher: detect | spl-check [--expected-sha256 HEX] | backup --out DIR [--include-userdata] [--include-sdcard]");
                Console.WriteLine("flash --plan JSON [--dry-run] [--allow-idb-update] [--skip-idb-if-current]");
                Console.WriteLine("flash-file --file IMAGE --lba ADDR [--dry-run] [--allow-idb-update] [--skip-idb-if-current]");
                Console.WriteLine("Device commands also accept --ddr FILE --usbplug FILE. adb <args...> | self-test");
                return 0;
            }
            if (options.Command == "adb")
            {
                StringBuilder arguments = new StringBuilder();
                foreach (string argument in options.AdbArguments)
                {
                    if (arguments.Length != 0) arguments.Append(' ');
                    arguments.Append(FlasherEngine.QuoteArgument(argument));
                }
                return engine.RunAdb(engine.ResolveDefaultAdbPath(), arguments.ToString(), Console.WriteLine);
            }
            using (Logger log = new Logger(Console.WriteLine))
            {
                if (options.Command == "detect" || options.Command == "spl-check")
                {
                    DeviceInfo device = engine.DetectDevice(options.DdrPath, options.UsbplugPath, log);
                    Console.WriteLine("Connected={0} Mode={1} HardwareId={2}", device.Connected, device.Mode, device.HardwareId);
                    Console.WriteLine("DevicePath=" + device.DevicePath);
                    Console.WriteLine("SplStatus=" + device.SplStatus);
                    Console.WriteLine("SplSha256=" + device.SplSha256);
                    if (!device.Connected) return 2;
                    if (options.Command == "spl-check")
                    {
                        if (string.IsNullOrEmpty(device.SplSha256)) return 2;
                        if (options.ExpectedSha256 != null && !string.Equals(options.ExpectedSha256, device.SplSha256, StringComparison.OrdinalIgnoreCase))
                        { Console.Error.WriteLine("SPL SHA256 MISMATCH"); return 2; }
                        Console.WriteLine(options.ExpectedSha256 == null ? "SPL READ PASSED" : "SPL SHA256 MATCH");
                    }
                    return 0;
                }
                Action<int, string, double> progress = delegate(int percent, string phase, double speed) {
                    Console.WriteLine("{0}% {1} {2:F1} MiB/s", percent, phase, speed);
                };
                if (options.Command == "backup") engine.Backup(options.Backup, progress, log);
                else engine.Flash(options.Flash, options.DryRun, progress, log);
            }
            return 0;
        }
    }

    internal static class SelfTest
    {
        private static void Require(bool condition, string message)
        {
            if (!condition) throw new InvalidOperationException("SELF-TEST FAILED: " + message);
        }

        private static void Reject(Action action, string message)
        {
            bool rejected = false;
            try { action(); }
            catch (InvalidOperationException) { rejected = true; }
            catch (InvalidDataException) { rejected = true; }
            catch (FileNotFoundException) { rejected = true; }
            catch (ArgumentException) { rejected = true; }
            Require(rejected, message);
        }

        private static void Put(byte[] data, int offset, byte[] value)
        {
            Buffer.BlockCopy(value, 0, data, offset, value.Length);
        }

        private static byte[] TestGpt(bool primary)
        {
            byte[] bytes = new byte[(primary ? 34 : 33) * 512];
            int h = primary ? 512 : 16384, a = primary ? 1024 : 0;
            Put(bytes, a, new Guid("0fc63daf-8483-4772-8e79-3d69d8477de4").ToByteArray());
            Put(bytes, a + 16, new Guid("f7a84232-811b-4f31-af3d-f60ea0f05520").ToByteArray());
            Put(bytes, a + 32, BitConverter.GetBytes(0x2000UL));
            Put(bytes, a + 40, BitConverter.GetBytes(0x2FFFUL));
            Put(bytes, a + 56, Encoding.Unicode.GetBytes("uboot"));
            Put(bytes, h, Encoding.ASCII.GetBytes("EFI PART"));
            Put(bytes, h + 8, BitConverter.GetBytes(0x10000u));
            Put(bytes, h + 12, BitConverter.GetBytes(92u));
            Put(bytes, h + 24, BitConverter.GetBytes(primary ? 1UL : Safety.TotalSectors - 1));
            Put(bytes, h + 32, BitConverter.GetBytes(primary ? Safety.TotalSectors - 1 : 1UL));
            Put(bytes, h + 40, BitConverter.GetBytes(34UL));
            Put(bytes, h + 48, BitConverter.GetBytes(Safety.BackupStart - 1));
            Put(bytes, h + 56, new Guid("1b551701-ac17-41ce-a978-496840fbef00").ToByteArray());
            Put(bytes, h + 72, BitConverter.GetBytes(primary ? 2UL : Safety.BackupStart));
            Put(bytes, h + 80, BitConverter.GetBytes(128u));
            Put(bytes, h + 84, BitConverter.GetBytes(128u));
            Put(bytes, h + 88, BitConverter.GetBytes(Gpt.Crc(bytes, a, 16384)));
            Put(bytes, h + 16, BitConverter.GetBytes(Gpt.Crc(bytes, h, 92)));
            if (primary)
            {
                bytes[450] = 0xEE; bytes[510] = 0x55; bytes[511] = 0xAA;
                Put(bytes, 454, BitConverter.GetBytes(1u));
                Put(bytes, 458, BitConverter.GetBytes((uint)(Safety.TotalSectors - 1)));
            }
            return bytes;
        }

        public static int Run()
        {
            Reject(delegate { Safety.CheckRange(64, 20, "idb", false); }, "IDB LBA 64 must be blocked by default");
            Reject(delegate { Safety.CheckRange(33, 2, "partition", false); }, "cross-boundary IDB overlap must be blocked");
            Safety.CheckRange(64, 20, "idb", false, true, true);
            Console.WriteLine("PASS IDB guard: LBA 34..0x1FFF blocked; LBA 64 allowed only with explicit unlock");

            byte[] primary = TestGpt(true), backup = TestGpt(false);
            Require(Gpt.Crc(Encoding.ASCII.GetBytes("123456789"), 0, 9) == 0xCBF43926u, "CRC32 reference vector");
            Gpt.Validate(primary, true); Gpt.Validate(backup, false); Gpt.ValidatePair(primary, backup);
            List<Partition> parts = Gpt.Parse(primary);
            Require(parts.Count == 1 && parts[0].Name == "uboot" && parts[0].Start == 8192 && parts[0].Sectors == 4096, "GPT parser");
            byte[] corrupt = (byte[])primary.Clone(); corrupt[600] ^= 1;
            Reject(delegate { Gpt.Validate(corrupt, true); }, "corrupt GPT header CRC32");
            corrupt = (byte[])primary.Clone(); corrupt[1024] ^= 1;
            Reject(delegate { Gpt.Validate(corrupt, true); }, "corrupt GPT array CRC32");
            Console.WriteLine("PASS GPT: CRC32 vector, primary/backup headers, partition array, pair and parser");

            byte[] head = new byte[4 * 1024 * 1024], sector = new byte[512], plain = new byte[20 * 512];
            Put(sector, 0, BitConverter.GetBytes(0x0FF0AA55u));
            Put(sector, 506, BitConverter.GetBytes((ushort)20));
            Put(sector, 508, BitConverter.GetBytes((ushort)248));
            Put(head, 64 * 512, IdB.ContinuousRc4(sector));
            Require(BitConverter.ToUInt32(head, 64 * 512) == IdB.EncryptedHeaderMagic &&
                BitConverter.ToString(head, 64 * 512, 4) == "3B-8C-DC-FC", "encrypted stock IDB magic/endian convention");
            for (int i = 0; i < plain.Length; i++) plain[i] = (byte)(i * 17 + 5);
            Put(plain, 0, Encoding.ASCII.GetBytes("RK33"));
            Put(head, 68 * 512, plain);
            uint lba;
            byte[] extracted = IdB.ExtractStockDdr(head, out lba);
            Require(lba == 64 && extracted.Length == 10240 && FlashPlan.HexHash(extracted) == FlashPlan.HexHash(IdB.ContinuousRc4(plain)), "stock DDR sector-4 extraction");
            Require(FlashPlan.HexHash(IdB.ContinuousRc4(extracted)) == FlashPlan.HexHash(plain), "continuous RC4 round-trip");
            SplInfo spl = IdB.FindSpl(head, 0);
            Require(spl.IdBLba == 64 && spl.Start == 88 && spl.Sectors == 228 && spl.Sha256.Length == 64, "SPL IDB region geometry/hash");
            string idbHash = FlashPlan.HexHash(head);
            Require(IdB.ShouldSkip(true, true, idbHash, idbHash), "matching IDB must skip when requested");
            Require(!IdB.ShouldSkip(false, true, idbHash, idbHash), "disabled skip must not skip");
            Require(!IdB.ShouldSkip(true, false, idbHash, idbHash), "non-IDB entry must not skip");
            byte[] changedDdr = (byte[])head.Clone(); changedDdr[68 * 512 + 100] ^= 1;
            Require(IdB.FindSpl(changedDdr, 0).Sha256 == spl.Sha256, "test same SPL with changed DDR");
            Require(IdB.ShouldSkip(true, true, spl.Sha256, IdB.FindSpl(changedDdr, 0).Sha256), "matching SPL must skip the IDB update when requested");
            byte[] changedSpl = (byte[])head.Clone(); changedSpl[88 * 512] ^= 1;
            Require(!IdB.ShouldSkip(true, true, spl.Sha256, IdB.FindSpl(changedSpl, 0).Sha256), "changed SPL must not skip");
            Console.WriteLine("PASS SPL: LBA 88..315 raw SHA256; matching SPL skips IDB, mismatched/disabled/non-IDB do not");
            head[68 * 512] ^= 1;
            Reject(delegate { uint unused; IdB.ExtractStockDdr(head, out unused); }, "invalid DDR signature");
            Console.WriteLine("PASS IDB: disk bytes 3B8CDCFC (LE 0xFCDC8C3B) -> 0x0FF0AA55; LBA 68, 20 sectors (10240 bytes), RK33 extraction");
            Console.WriteLine("PASS RK RC4: hardware key and continuous 10240-byte round-trip");

            string temp = Path.Combine(Path.GetTempPath(), "E1Flasher-selftest-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(temp);
            try
            {
                string backupDir = Path.Combine(temp, "backup"), exeDir = Path.Combine(temp, "exe"), inputDir = Path.Combine(temp, "package");
                Directory.CreateDirectory(backupDir); Directory.CreateDirectory(exeDir); Directory.CreateDirectory(inputDir);
                string stock = Path.Combine(backupDir, "ddr_stock_v129.bin"), external = Path.Combine(temp, "custom-ddr.bin");
                File.WriteAllBytes(stock, extracted); File.WriteAllBytes(external, new byte[] { 2, 7 });
                Require(DdrSelection.FindStock(exeDir, inputDir, backupDir) == stock, "stock auto-detection in backup directory");
                Require(DdrSelection.Select(false, stock, external) == stock, "default stock selection");
                Require(DdrSelection.Select(true, stock, external) == external, "explicit external selection");
                Reject(delegate { DdrSelection.Select(true, stock, null); }, "external mode must not silently fall back to stock");
                string local = Path.Combine(inputDir, "ddr_stock_v129.bin");
                File.WriteAllBytes(local, extracted);
                Require(DdrSelection.FindStock(exeDir, inputDir, backupDir) == local, "same-directory stock precedence");
                Console.WriteLine("PASS dual DDR: stock default/auto-detection, explicit external, no silent fallback");

                string idbFile = Path.Combine(temp, "idbloader.img");
                byte[] idb = new byte[252 * 512]; Buffer.BlockCopy(changedDdr, 64 * 512, idb, 0, idb.Length);
                File.WriteAllBytes(idbFile, idb);
                using (Logger log = new Logger(null))
                {
                    Reject(delegate { using (FlashPlan forbidden = FlashPlan.Single(idbFile, 64, 0, false, false, log)) { } }, "protected IDB preflight");
                    using (FlashPlan compareOnly = FlashPlan.Single(idbFile, 64, 0, false, false, log, true))
                        Require(compareOnly.Entries.Count == 1 && !compareOnly.Entries[0].SkipWrite, "comparison preflight must not grant skip/write permission");
                    Safety.CheckRange(64, 252, "idb", false, true, true);
                }
                CliOptions parsed = Cli.Parse(new string[] { "flash", "--plan", "pack.json", "--dry-run", "--skip-idb-if-current" });
                Require(parsed.DryRun && parsed.Flash.ProtectIdb && parsed.Flash.SkipIdbIfSplMatches, "CLI safe flash defaults");
                parsed = Cli.Parse(new string[] { "flash-file", "--file", "idbloader.img", "--lba", "0x40", "--allow-idb-update" });
                Require(parsed.Flash.SingleTargetLba == 64 && !parsed.Flash.ProtectIdb && parsed.Flash.InputKind == FlashInputKind.SingleImageOrKloader, "CLI explicit IDB target/unlock");
                parsed = Cli.Parse(new string[] { "backup", "--out", "backup", "--include-userdata", "--include-sdcard", "--ddr", "ddr.bin", "--usbplug", "plug.bin" });
                Require(parsed.Backup.IncludeUserdata && parsed.Backup.IncludeSdcard && parsed.Backup.DdrSource == DdrSourceKind.ExternalDownloaded, "CLI backup flags/DDR");
                Require(Cli.Parse(new string[] { "--dry-run", "--plan", "pack.json" }).DryRun, "legacy offline preflight");
                Require(Cli.Parse(new string[] { "adb", "shell", "echo hello" }).AdbArguments.Length == 2, "ADB CLI argument boundaries");
                Require(Cli.Parse(new string[] { "spl-check", "--expected-sha256", idbHash }).ExpectedSha256 == idbHash, "SPL CLI expected hash");
                Require(Cli.Parse(new string[] { "--self-test" }).Command == "self-test", "CLI self-test alias");
                Reject(delegate { Cli.Parse(new string[] { "flash-file", "--file", "bad.img" }); }, "CLI must require explicit LBA");
                Reject(delegate { Cli.Parse(new string[] { "flash-file", "--file", "bad.img", "--lba", "-1" }); }, "negative LBA");
                Reject(delegate { Cli.Parse(new string[] { "backup", "--out" }); }, "missing CLI value");
                Reject(delegate { Cli.Parse(new string[] { "backup", "--out", "dir", "--allow-idb-update" }); }, "inapplicable destructive CLI flag");
                Console.WriteLine("PASS CLI: commands/aliases, explicit LBA/unlock, backup/DDR flags, SPL hash, argument boundaries and invalid-input rejection");
            }
            finally { Directory.Delete(temp, true); }
            Console.WriteLine("SELF-TEST PASSED (no device access)");
            return 0;
        }
    }
}
