using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace E1Flasher
{
    internal static class Native
    {
        public static readonly Guid GUID_DEVINTERFACE_USB_DEVICE =
            new Guid("a5dcbf10-6530-11d2-901f-00c04fb951ed");

        public static readonly Guid GUID_ROCKUSB_ALT =
            new Guid("00873fdf-cafe-80ee-aa5e-00c04fb1720b");

        public const uint DIGCF_PRESENT = 0x00000002;
        public const uint DIGCF_DEVICEINTERFACE = 0x00000010;

        public const uint GENERIC_READ = 0x80000000;
        public const uint GENERIC_WRITE = 0x40000000;
        public const uint FILE_SHARE_READ = 0x00000001;
        public const uint FILE_SHARE_WRITE = 0x00000002;
        public const uint OPEN_EXISTING = 3;
        public const uint FILE_FLAG_OVERLAPPED = 0x40000000;

        public const uint ERROR_IO_PENDING = 997;
        public const uint WAIT_OBJECT_0 = 0x00000000;
        public const uint WAIT_TIMEOUT = 0x00000102;

        // Verified from rockusb.sys IRP_MJ_DEVICE_CONTROL (0x14000123c..0x14000133a):
        // 0x8000A000 = BootROM EP0 vendor request 0x0471 (RAM-only DDR init)
        // 0x8000A004 = BootROM EP0 vendor request 0x0472 (RAM-only usbplug)
        // 0x8000A008 = abort + reset all USB pipes
        // 0x00220008 = reset single USB pipe
        public const uint IOCTL_ROCKUSB_DOWNLOAD_471 = 0x8000A000;
        public const uint IOCTL_ROCKUSB_DOWNLOAD_472 = 0x8000A004;
        public const uint IOCTL_ROCKUSB_ABORT_RESET_ALL_PIPES = 0x8000A008;
        public const uint IOCTL_ROCKUSB_RESET_PIPE = 0x00220008;

        public static readonly IntPtr INVALID_HANDLE_VALUE = new IntPtr(-1);

        [StructLayout(LayoutKind.Sequential)]
        public struct SP_DEVICE_INTERFACE_DATA
        {
            public uint cbSize;
            public Guid InterfaceClassGuid;
            public uint Flags;
            public IntPtr Reserved;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct OVERLAPPED
        {
            public IntPtr Internal;
            public IntPtr InternalHigh;
            public uint Offset;
            public uint OffsetHigh;
            public IntPtr hEvent;
        }

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern IntPtr SetupDiGetClassDevs(
            ref Guid ClassGuid, IntPtr Enumerator, IntPtr hwndParent, uint Flags);

        [DllImport("setupapi.dll", SetLastError = true)]
        public static extern bool SetupDiEnumDeviceInterfaces(
            IntPtr DeviceInfoSet, IntPtr DeviceInfoData, ref Guid InterfaceClassGuid,
            uint MemberIndex, ref SP_DEVICE_INTERFACE_DATA DeviceInterfaceData);

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern bool SetupDiGetDeviceInterfaceDetail(
            IntPtr DeviceInfoSet, ref SP_DEVICE_INTERFACE_DATA DeviceInterfaceData,
            IntPtr DeviceInterfaceDetailData, uint DeviceInterfaceDetailDataSize,
            out uint RequiredSize, IntPtr DeviceInfoData);

        [DllImport("setupapi.dll", SetLastError = true)]
        public static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern IntPtr CreateFile(
            string lpFileName, uint dwDesiredAccess, uint dwShareMode,
            IntPtr lpSecurityAttributes, uint dwCreationDisposition,
            uint dwFlagsAndAttributes, IntPtr hTemplateFile);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool CloseHandle(IntPtr hObject);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool ReadFile(
            IntPtr hFile, byte[] lpBuffer, uint nNumberOfBytesToRead,
            out uint lpNumberOfBytesRead, ref OVERLAPPED lpOverlapped);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool WriteFile(
            IntPtr hFile, byte[] lpBuffer, uint nNumberOfBytesToWrite,
            out uint lpNumberOfBytesWritten, ref OVERLAPPED lpOverlapped);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool GetOverlappedResult(
            IntPtr hFile, ref OVERLAPPED lpOverlapped,
            out uint lpNumberOfBytesTransferred, bool bWait);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool CancelIoEx(IntPtr hFile, IntPtr lpOverlapped);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern IntPtr CreateEvent(
            IntPtr lpEventAttributes, bool bManualReset, bool bInitialState, string lpName);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool ResetEvent(IntPtr hEvent);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool DeviceIoControl(
            IntPtr hDevice, uint dwIoControlCode,
            IntPtr lpInBuffer, uint nInBufferSize,
            IntPtr lpOutBuffer, uint nOutBufferSize,
            out uint lpBytesReturned, IntPtr lpOverlapped);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool DeviceIoControl(
            IntPtr hDevice, uint dwIoControlCode,
            byte[] lpInBuffer, uint nInBufferSize,
            IntPtr lpOutBuffer, uint nOutBufferSize,
            out uint lpBytesReturned, IntPtr lpOverlapped);
    }

    internal sealed class Logger : IDisposable
    {
        private readonly Action<string> _sink;
        private readonly object _lock = new object();

        public Logger(Action<string> sink)
        {
            _sink = sink;
        }

        public void Info(string msg)
        {
            string line = string.Format("[{0:HH:mm:ss}] {1}", DateTime.Now, msg);
            lock (_lock)
            {
                if (_sink != null) _sink(line);
            }
        }

        public void FileOnly(string msg)
        {
            string line = string.Format("[{0:HH:mm:ss}] {1}", DateTime.Now, msg);
            lock (_lock)
            {
                if (_sink != null) _sink(line);
            }
        }

        public void Dispose()
        {
        }
    }

    internal sealed class RockusbDevice : IDisposable
    {
        // No erase / upgrade-loader commands. The sole eMMC write route is
        // WriteLba, gated by preflight, exact capacity, and explicit session IDB permission.
        public const byte OP_TEST_UNIT_READY = 0x00;
        public const byte OP_READ_FLASH_INFO = 0x1A;
        public const byte OP_LBA_READ_10 = 0x14;
        private const byte OP_LBA_WRITE_10 = 0x15;
        public const byte OP_READ_CAPABILITY = 0xAA;
        public const byte OP_RESET_TO_MASKROM = 0xFF;

        private readonly string _devicePath;
        private IntPtr _hDev = Native.INVALID_HANDLE_VALUE;
        private IntPtr _hPipeIn = Native.INVALID_HANDLE_VALUE;
        private IntPtr _hPipeOut = Native.INVALID_HANDLE_VALUE;
        private IntPtr _evRead = IntPtr.Zero;
        private IntPtr _evWrite = IntPtr.Zero;
        private uint _tag = 0x1000;
        private bool _capacityChecked;
        private readonly bool _idbUnlocked;

        public string DevicePath { get { return _devicePath; } }
        public bool PipesOpen { get { return _hPipeIn != Native.INVALID_HANDLE_VALUE && _hPipeOut != Native.INVALID_HANDLE_VALUE; } }

        public RockusbDevice(string devicePath, bool idbUnlocked = false)
        {
            _devicePath = devicePath;
            _idbUnlocked = idbUnlocked;
        }

        private static void EnforceOpcode(byte opcode)
        {
            if (opcode != OP_TEST_UNIT_READY &&
                opcode != OP_READ_FLASH_INFO &&
                opcode != OP_LBA_READ_10 &&
                opcode != OP_LBA_WRITE_10 &&
                opcode != OP_READ_CAPABILITY &&
                opcode != OP_RESET_TO_MASKROM)
            {
                throw new InvalidOperationException(
                    string.Format("BLOCKED disallowed Rockusb opcode 0x{0:X2}", opcode));
            }
        }

        public void OpenControlOnly()
        {
            _hDev = Native.CreateFile(
                _devicePath,
                Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE,
                IntPtr.Zero,
                Native.OPEN_EXISTING,
                0,
                IntPtr.Zero);
            if (_hDev == Native.INVALID_HANDLE_VALUE)
                throw new IOException("Open device control handle failed, Win32Err=" + Marshal.GetLastWin32Error());
        }

        public void Open(bool requirePipes)
        {
            _evRead = Native.CreateEvent(IntPtr.Zero, true, false, null);
            _evWrite = Native.CreateEvent(IntPtr.Zero, true, false, null);
            if (_evRead == IntPtr.Zero || _evWrite == IntPtr.Zero)
                throw new IOException("CreateEvent failed: " + Marshal.GetLastWin32Error());

            _hDev = Native.CreateFile(
                _devicePath,
                Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE,
                IntPtr.Zero,
                Native.OPEN_EXISTING,
                0,
                IntPtr.Zero);

            // Verified from rockusb.sys BulkUsb_PipeWithName (0x140004285 / 0x1400042bd):
            // PIPE0 -> Bulk IN (EP 0x81), PIPE1 -> Bulk OUT (EP 0x02)
            _hPipeIn = Native.CreateFile(
                _devicePath + "\\PIPE0",
                Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE,
                IntPtr.Zero,
                Native.OPEN_EXISTING,
                Native.FILE_FLAG_OVERLAPPED,
                IntPtr.Zero);

            _hPipeOut = Native.CreateFile(
                _devicePath + "\\PIPE1",
                Native.GENERIC_READ | Native.GENERIC_WRITE,
                Native.FILE_SHARE_READ | Native.FILE_SHARE_WRITE,
                IntPtr.Zero,
                Native.OPEN_EXISTING,
                Native.FILE_FLAG_OVERLAPPED,
                IntPtr.Zero);

            if (requirePipes)
            {
                if (_hPipeIn == Native.INVALID_HANDLE_VALUE)
                    throw new IOException("Open PIPE0 (Bulk IN) failed, Win32Err=" + Marshal.GetLastWin32Error());
                if (_hPipeOut == Native.INVALID_HANDLE_VALUE)
                    throw new IOException("Open PIPE1 (Bulk OUT) failed, Win32Err=" + Marshal.GetLastWin32Error());
            }
            else if (_hDev == Native.INVALID_HANDLE_VALUE)
            {
                throw new IOException("Open device handle failed, Win32Err=" + Marshal.GetLastWin32Error());
            }
        }

        public void ResetPipes()
        {
            uint ret;
            if (_hDev != Native.INVALID_HANDLE_VALUE)
                Native.DeviceIoControl(_hDev, Native.IOCTL_ROCKUSB_ABORT_RESET_ALL_PIPES, IntPtr.Zero, 0, IntPtr.Zero, 0, out ret, IntPtr.Zero);
            if (_hPipeIn != Native.INVALID_HANDLE_VALUE)
                Native.DeviceIoControl(_hPipeIn, Native.IOCTL_ROCKUSB_RESET_PIPE, IntPtr.Zero, 0, IntPtr.Zero, 0, out ret, IntPtr.Zero);
            if (_hPipeOut != Native.INVALID_HANDLE_VALUE)
                Native.DeviceIoControl(_hPipeOut, Native.IOCTL_ROCKUSB_RESET_PIPE, IntPtr.Zero, 0, IntPtr.Zero, 0, out ret, IntPtr.Zero);
        }

        // Exact bit-for-bit match of rkdeveloptool _Z13CRC_Calculateth / _Z9CRC_CCITTPhj (0x15a20)
        public static ushort RkCrcCcitt(byte[] data, int len)
        {
            ushort crc = 0xFFFF;
            for (int i = 0; i < len; i++)
            {
                byte b = data[i];
                for (int mask = 0x80; mask != 0; mask >>= 1)
                {
                    bool msb = (crc & 0x8000) != 0;
                    crc = (ushort)(crc << 1);
                    if (msb) crc ^= 0x1021;
                    if ((b & mask) != 0) crc ^= 0x1021;
                }
            }
            return crc;
        }

        // RAM-ONLY BootROM 0x0471 / 0x0472 upload via rockusb.sys IOCTL 0x8000A000 / 0x8000A004
        // Exact match of rkdeveloptool RKU_DeviceRequest (0x16e90)
        public void BootRomDownloadRamOnly(ushort reqCode, byte[] payload, Logger log)
        {
            if (reqCode != 0x0471 && reqCode != 0x0472)
                throw new ArgumentException("Only 0x0471 / 0x0472 allowed");
            if (_hDev == Native.INVALID_HANDLE_VALUE)
                throw new InvalidOperationException("Control handle not open");

            uint ioctl = (reqCode == 0x0471) ? Native.IOCTL_ROCKUSB_DOWNLOAD_471 : Native.IOCTL_ROCKUSB_DOWNLOAD_472;
            int origLen = payload.Length;
            int crcInputLen = origLen;
            bool needExtraZero = false;
            int mod = origLen & 0xFFF;
            if (mod == 0xFFE)
            {
                needExtraZero = true;
            }
            else if (mod == 0xFFF)
            {
                crcInputLen = origLen + 1;
            }

            byte[] buf = new byte[crcInputLen + 2];
            Buffer.BlockCopy(payload, 0, buf, 0, origLen);
            ushort crc = RkCrcCcitt(buf, crcInputLen);
            buf[crcInputLen] = (byte)((crc >> 8) & 0xFF);
            buf[crcInputLen + 1] = (byte)(crc & 0xFF);

            int total = crcInputLen + 2;
            log.Info(string.Format("[BROM] 0x{0:X4}: orig={1}B total_with_crc={2}B crc=0x{3:X4} head8={4}",
                reqCode, origLen, total, crc, BitConverter.ToString(buf, 0, Math.Min(8, total)).Replace("-", "").ToLowerInvariant()));

            Stopwatch sw = Stopwatch.StartNew();
            int off = 0;
            int idx = 0;
            while (off < total)
            {
                int chunkLen = Math.Min(4096, total - off);
                byte[] chunk = new byte[chunkLen];
                Buffer.BlockCopy(buf, off, chunk, 0, chunkLen);
                uint ret = 0;
                bool ok = Native.DeviceIoControl(_hDev, ioctl, chunk, (uint)chunkLen, IntPtr.Zero, 0, out ret, IntPtr.Zero);
                if (!ok)
                {
                    int err = Marshal.GetLastWin32Error();
                    throw new IOException(string.Format("BootROM 0x{0:X4} upload failed at chunk #{1} offset {2}/{3} (elapsed={4}ms), Win32Err={5}",
                        reqCode, idx, off, total, sw.ElapsedMilliseconds, err));
                }
                off += chunkLen;
                idx++;
            }

            if (needExtraZero)
            {
                byte[] z = new byte[1] { 0 };
                uint ret = 0;
                if (!Native.DeviceIoControl(_hDev, ioctl, z, 1, IntPtr.Zero, 0, out ret, IntPtr.Zero))
                    throw new IOException(string.Format("BootROM 0x{0:X4} final zero byte failed, Win32Err={1}",
                        reqCode, Marshal.GetLastWin32Error()));
            }
            log.Info(string.Format("[BROM] 0x{0:X4} 传输完成: {1} chunks ({2} bytes) in {3}ms", reqCode, idx, total, sw.ElapsedMilliseconds));
        }

        private int WritePipe(byte[] data, int len, uint timeoutMs)
        {
            // P/Invoke pins arrays only during the call, not the pending I/O.
            GCHandle pinned = GCHandle.Alloc(data, GCHandleType.Pinned);
            try
            {
            Native.ResetEvent(_evWrite);
            Native.OVERLAPPED ov = new Native.OVERLAPPED();
            ov.hEvent = _evWrite;
            uint written = 0;
            bool ok = Native.WriteFile(_hPipeOut, data, (uint)len, out written, ref ov);
            if (!ok)
            {
                int err = Marshal.GetLastWin32Error();
                if (err != Native.ERROR_IO_PENDING)
                    throw new IOException("WriteFile(PIPE1) failed, Win32Err=" + err);
                uint w = Native.WaitForSingleObject(_evWrite, timeoutMs);
                if (w == Native.WAIT_TIMEOUT)
                {
                    Native.CancelIoEx(_hPipeOut, IntPtr.Zero);
                    Native.GetOverlappedResult(_hPipeOut, ref ov, out written, true);
                    throw new TimeoutException("WriteFile(PIPE1) timed out (" + timeoutMs + "ms)");
                }
                if (w != Native.WAIT_OBJECT_0)
                {
                    Native.CancelIoEx(_hPipeOut, IntPtr.Zero);
                    Native.GetOverlappedResult(_hPipeOut, ref ov, out written, true);
                    throw new IOException("WaitForSingleObject(Write) returned " + w);
                }
                if (!Native.GetOverlappedResult(_hPipeOut, ref ov, out written, false))
                    throw new IOException("GetOverlappedResult(Write) failed, Win32Err=" + Marshal.GetLastWin32Error());
            }
            return (int)written;
            }
            finally { pinned.Free(); }
        }

        private int ReadPipe(byte[] buf, int len, uint timeoutMs)
        {
            GCHandle pinned = GCHandle.Alloc(buf, GCHandleType.Pinned);
            try
            {
            Native.ResetEvent(_evRead);
            Native.OVERLAPPED ov = new Native.OVERLAPPED();
            ov.hEvent = _evRead;
            uint read = 0;
            bool ok = Native.ReadFile(_hPipeIn, buf, (uint)len, out read, ref ov);
            if (!ok)
            {
                int err = Marshal.GetLastWin32Error();
                if (err != Native.ERROR_IO_PENDING)
                    throw new IOException("ReadFile(PIPE0) failed, Win32Err=" + err);
                uint w = Native.WaitForSingleObject(_evRead, timeoutMs);
                if (w == Native.WAIT_TIMEOUT)
                {
                    Native.CancelIoEx(_hPipeIn, IntPtr.Zero);
                    Native.GetOverlappedResult(_hPipeIn, ref ov, out read, true);
                    throw new TimeoutException("ReadFile(PIPE0) timed out (" + timeoutMs + "ms)");
                }
                if (w != Native.WAIT_OBJECT_0)
                {
                    Native.CancelIoEx(_hPipeIn, IntPtr.Zero);
                    Native.GetOverlappedResult(_hPipeIn, ref ov, out read, true);
                    throw new IOException("WaitForSingleObject(Read) returned " + w);
                }
                if (!Native.GetOverlappedResult(_hPipeIn, ref ov, out read, false))
                    throw new IOException("GetOverlappedResult(Read) failed, Win32Err=" + Marshal.GetLastWin32Error());
            }
            return (int)read;
            }
            finally { pinned.Free(); }
        }

        private void ReadExact(byte[] buf, int expectedLen, uint timeoutMs)
        {
            int got = 0;
            byte[] tmp = null;
            while (got < expectedLen)
            {
                int remain = expectedLen - got;
                if (got == 0)
                {
                    int n = ReadPipe(buf, remain, timeoutMs);
                    if (n <= 0) throw new IOException("ReadExact got 0 bytes");
                    got += n;
                }
                else
                {
                    if (tmp == null || tmp.Length < remain) tmp = new byte[remain];
                    int n = ReadPipe(tmp, remain, timeoutMs);
                    if (n <= 0) throw new IOException("ReadExact got 0 bytes at offset " + got);
                    Buffer.BlockCopy(tmp, 0, buf, got, n);
                    got += n;
                }
            }
        }

        private byte[] BuildCbw(byte opcode, uint transferLen, byte flags, byte cdbLen, out uint tag)
        {
            EnforceOpcode(opcode);
            _tag++;
            tag = _tag;
            byte[] cbw = new byte[31];
            cbw[0] = (byte)'U';
            cbw[1] = (byte)'S';
            cbw[2] = (byte)'B';
            cbw[3] = (byte)'C';
            cbw[4] = (byte)(tag & 0xFF);
            cbw[5] = (byte)((tag >> 8) & 0xFF);
            cbw[6] = (byte)((tag >> 16) & 0xFF);
            cbw[7] = (byte)((tag >> 24) & 0xFF);
            cbw[8] = (byte)(transferLen & 0xFF);
            cbw[9] = (byte)((transferLen >> 8) & 0xFF);
            cbw[10] = (byte)((transferLen >> 16) & 0xFF);
            cbw[11] = (byte)((transferLen >> 24) & 0xFF);
            cbw[12] = flags;
            cbw[13] = 0;
            cbw[14] = cdbLen;
            cbw[15] = opcode;
            return cbw;
        }

        private byte[] ReadAndCheckCsw(uint expectedTag, uint timeoutMs)
        {
            byte[] raw = new byte[512];
            int got = 0;
            while (got < 13)
            {
                byte[] tmp = got == 0 ? raw : new byte[512];
                int n = ReadPipe(tmp, 512, timeoutMs);
                if (n <= 0) throw new IOException("CSW read got 0 bytes");
                if (got > 0) Buffer.BlockCopy(tmp, 0, raw, got, Math.Min(n, raw.Length - got));
                got += n;
            }
            byte[] csw = new byte[13];
            Buffer.BlockCopy(raw, 0, csw, 0, 13);
            if (csw[0] != (byte)'U' || csw[1] != (byte)'S' || csw[2] != (byte)'B' || csw[3] != (byte)'S')
                throw new IOException("Invalid CSW signature: " + BitConverter.ToString(csw));
            uint cswTag = BitConverter.ToUInt32(csw, 4);
            if (cswTag != expectedTag)
                throw new IOException(string.Format("CSW tag mismatch: got 0x{0:X8}, expected 0x{1:X8}", cswTag, expectedTag));
            if (csw[12] != 0)
                throw new IOException(string.Format("CSW status non-zero: status={0} csw={1}", csw[12], BitConverter.ToString(csw)));
            return csw;
        }

        public byte[] TestUnitReady(uint timeoutMs)
        {
            uint tag;
            byte[] cbw = BuildCbw(OP_TEST_UNIT_READY, 0, 0x80, 6, out tag);
            int w = WritePipe(cbw, 31, timeoutMs);
            if (w != 31) throw new IOException("TUR short write: " + w);
            return ReadAndCheckCsw(tag, timeoutMs);
        }

        // Volatile reboot from U-Boot Loader into BootROM Maskrom (subcode=3 -> PMU reg 0xFF000500 = 0xEF08A53C, 0 flash writes)
        public void SwitchLoaderToMaskromVolatile(uint timeoutMs)
        {
            uint tag;
            byte[] cbw = BuildCbw(OP_RESET_TO_MASKROM, 0, 0x00, 6, out tag);
            cbw[16] = 0x03; // RST_BOOTROM_SUBCODE only!
            int w = WritePipe(cbw, 31, timeoutMs);
            if (w != 31) throw new IOException("ResetToMaskrom short write: " + w);
            try { ReadAndCheckCsw(tag, 2000); } catch { /* device may disconnect immediately */ }
        }

        public byte[] ReadFlashInfo(uint timeoutMs)
        {
            uint tag;
            byte[] cbw = BuildCbw(OP_READ_FLASH_INFO, 11, 0x80, 6, out tag);
            int w = WritePipe(cbw, 31, timeoutMs);
            if (w != 31) throw new IOException("RFI short write: " + w);
            byte[] buf = new byte[512];
            int n = ReadPipe(buf, 512, timeoutMs);
            if (n < 11)
                throw new IOException("RFI short read: " + n);
            ReadAndCheckCsw(tag, timeoutMs);
            byte[] res = new byte[n];
            Buffer.BlockCopy(buf, 0, res, 0, n);
            return res;
        }

        public byte[] ReadCapability(uint timeoutMs)
        {
            uint tag;
            byte[] cbw = BuildCbw(OP_READ_CAPABILITY, 8, 0x80, 6, out tag);
            int w = WritePipe(cbw, 31, timeoutMs);
            if (w != 31) throw new IOException("RCB short write: " + w);
            byte[] buf = new byte[512];
            int n = ReadPipe(buf, 512, timeoutMs);
            if (n < 8) throw new IOException("RCB short read: " + n);
            ReadAndCheckCsw(tag, timeoutMs);
            byte[] res = new byte[n];
            Buffer.BlockCopy(buf, 0, res, 0, n);
            return res;
        }

        public void CheckExactCapacity(Logger log)
        {
            byte[] info = ReadFlashInfo(8000);
            uint total = BitConverter.ToUInt32(info, 0);
            log.Info("READ_FLASH_INFO total_sectors=" + total + " raw=" + BitConverter.ToString(info));
            if (total != Safety.TotalSectors)
                throw new InvalidOperationException("FATAL: wrong eMMC capacity; expected 60620800 sectors, got " + total);
            _capacityChecked = true;
        }

        public void WriteLba(Entry entry, ulong offsetSectors, ushort count, byte[] data)
        {
            // Repeat at the final hardware boundary; JSON cannot disable these checks.
            if (!_capacityChecked) throw new InvalidOperationException("FATAL: capacity not checked");
            Safety.CheckRange(entry.Start, entry.Sectors, entry.Kind, entry.AllowTrust, true, _idbUnlocked);
            if (!entry.Validated || count == 0 || count > 128 || offsetSectors > entry.Sectors ||
                (ulong)count > entry.Sectors - offsetSectors || data.Length < count * 512)
                throw new InvalidOperationException("FATAL: write is outside validated entry");
            if ((entry.Kind == "gpt_primary" || entry.Kind == "gpt_backup") && !entry.GptValidated)
                throw new InvalidOperationException("FATAL: GPT signature/CRC was not validated");
            uint lba = checked((uint)(entry.Start + offsetSectors));
            Safety.CheckRange(lba, count, entry.Kind, entry.AllowTrust, false, _idbUnlocked);
            uint tag;
            byte[] cbw = BuildCbw(OP_LBA_WRITE_10, (uint)count * 512, 0x00, 10, out tag);
            cbw[17] = (byte)(lba >> 24); cbw[18] = (byte)(lba >> 16);
            cbw[19] = (byte)(lba >> 8); cbw[20] = (byte)lba;
            cbw[22] = (byte)(count >> 8); cbw[23] = (byte)count;
            if (WritePipe(cbw, 31, 15000) != 31) throw new IOException("WriteLBA short CBW write");
            if (WritePipe(data, count * 512, 15000) != count * 512) throw new IOException("WriteLBA short data write");
            ReadAndCheckCsw(tag, 15000);
        }

        public void RebootExplicitly()
        {
            uint tag;
            byte[] cbw = BuildCbw(OP_RESET_TO_MASKROM, 0, 0x00, 6, out tag);
            cbw[16] = 0; // Only reached for an explicit --reboot after all verification.
            if (WritePipe(cbw, 31, 3000) != 31) throw new IOException("RESET_DEVICE short write");
            try { ReadAndCheckCsw(tag, 2000); } catch (IOException) { } catch (TimeoutException) { }
        }

        public void ReadLba(uint startLba, ushort sectorCount, byte[] dstBuf, uint timeoutMs)
        {
            if (sectorCount == 0) return;
            uint byteLen = (uint)sectorCount * 512u;
            if (dstBuf.Length < byteLen)
                throw new ArgumentException("dstBuf too small");

            uint tag;
            byte[] cbw = BuildCbw(OP_LBA_READ_10, byteLen, 0x80, 10, out tag);
            cbw[16] = 0x00;
            cbw[17] = (byte)((startLba >> 24) & 0xFF);
            cbw[18] = (byte)((startLba >> 16) & 0xFF);
            cbw[19] = (byte)((startLba >> 8) & 0xFF);
            cbw[20] = (byte)(startLba & 0xFF);
            cbw[21] = 0x00;
            cbw[22] = (byte)((sectorCount >> 8) & 0xFF);
            cbw[23] = (byte)(sectorCount & 0xFF);

            int w = WritePipe(cbw, 31, timeoutMs);
            if (w != 31) throw new IOException("ReadLBA short write: " + w);
            ReadExact(dstBuf, (int)byteLen, timeoutMs);
            ReadAndCheckCsw(tag, timeoutMs);
        }

        public void Dispose()
        {
            if (_hPipeIn != Native.INVALID_HANDLE_VALUE) { Native.CloseHandle(_hPipeIn); _hPipeIn = Native.INVALID_HANDLE_VALUE; }
            if (_hPipeOut != Native.INVALID_HANDLE_VALUE) { Native.CloseHandle(_hPipeOut); _hPipeOut = Native.INVALID_HANDLE_VALUE; }
            if (_hDev != Native.INVALID_HANDLE_VALUE) { Native.CloseHandle(_hDev); _hDev = Native.INVALID_HANDLE_VALUE; }
            if (_evRead != IntPtr.Zero) { Native.CloseHandle(_evRead); _evRead = IntPtr.Zero; }
            if (_evWrite != IntPtr.Zero) { Native.CloseHandle(_evWrite); _evWrite = IntPtr.Zero; }
        }
    }

    internal static class Safety
    {
        public const ulong TotalSectors = 60620800;
        public const ulong BackupStart = TotalSectors - 33;

        public static bool IsIdbRange(ulong start, ulong count)
        {
            return count > 0 && start >= 34 && start <= 0x1FFF && count <= 0x2000 - start;
        }

        public static bool Overlaps(ulong start, ulong count, ulong first, ulong last)
        {
            return count != 0 && start <= last && (start >= first || count - 1 >= first - start);
        }

        public static void CheckRange(ulong start, ulong count, string kind, bool allowTrust, bool wholeEntry = true, bool idbUnlocked = false)
        {
            if (count == 0 || start >= TotalSectors || count > TotalSectors - start)
                throw new InvalidOperationException("FATAL: write outside 60620800-sector eMMC");
            if (Overlaps(start, count, 34, 0x1FFF) && !idbUnlocked)
                throw new InvalidOperationException("FATAL: FORBIDDEN IDB write overlaps LBA 34..0x1FFF (stock DDR V1.29 + Boot1); write blocked");
            if (Overlaps(start, count, 0x3000, 0x3FFF) && !allowTrust)
                throw new InvalidOperationException("FATAL: trust overlap requires entry allow_trust=true");
            if (Overlaps(start, count, 0, 33) && kind != "gpt_primary")
                throw new InvalidOperationException("FATAL: primary GPT write requires kind=gpt_primary");
            if (Overlaps(start, count, BackupStart, TotalSectors - 1) && kind != "gpt_backup")
                throw new InvalidOperationException("FATAL: backup GPT write requires kind=gpt_backup");
            if (kind == "gpt_primary" && (start > 33 || count > 34 - start || (wholeEntry && (start != 0 || count != 34))))
                throw new InvalidOperationException("FATAL: primary GPT must be exactly LBA 0..33");
            if (kind == "gpt_backup" && (start < BackupStart || (wholeEntry && (start != BackupStart || count != 33))))
                throw new InvalidOperationException("FATAL: backup GPT must be exactly LBA 60620767..60620799");
            if (kind != "partition" && kind != "idb" && kind != "gpt_primary" && kind != "gpt_backup")
                throw new InvalidOperationException("FATAL: unknown entry kind: " + kind);
            if (kind == "idb" && (start < 34 || start > 0x1FFF || count > 0x2000 - start))
                throw new InvalidOperationException("FATAL: IDB image must stay within LBA 34..0x1FFF");
        }
    }

    internal sealed class Entry : IDisposable
    {
        public string Name, Kind, Image, Sha256;
        public ulong Start, Sectors, MaxSectors;
        public bool AllowTrust, Validated, GptValidated, SkipWrite;
        public FileStream Stream;
        public long ImageBytes;
        public byte[] GptBytes;
        public void Dispose() { if (Stream != null) Stream.Dispose(); }
    }

    internal static class Gpt
    {
        public static uint Crc(byte[] data, int offset, int length)
        {
            uint crc = 0xFFFFFFFF;
            for (int i = offset; i < offset + length; i++)
            {
                crc ^= data[i];
                for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xEDB88320u : 0u);
            }
            return ~crc;
        }

        public static List<Partition> Parse(byte[] primary)
        {
            Validate(primary, true);
            List<Partition> result = new List<Partition>();
            for (int i = 0; i < 128; i++)
            {
                int off = 1024 + i * 128;
                bool used = false;
                for (int j = 0; j < 16; j++) used |= primary[off + j] != 0;
                if (!used) continue;
                ulong first = BitConverter.ToUInt64(primary, off + 32);
                ulong last = BitConverter.ToUInt64(primary, off + 40);
                string name = Encoding.Unicode.GetString(primary, off + 56, 72).TrimEnd('\0');
                result.Add(new Partition { Name = name, Start = first, Sectors = last - first + 1 });
            }
            return result;
        }

        public static void Validate(byte[] bytes, bool primary)
        {
            if (bytes.Length != (primary ? 34 : 33) * 512) throw new InvalidDataException("GPT image length mismatch");
            int h = primary ? 512 : 16384, a = primary ? 1024 : 0;
            if (Encoding.ASCII.GetString(bytes, h, 8) != "EFI PART") throw new InvalidDataException("GPT missing EFI PART signature");
            if (BitConverter.ToUInt32(bytes, h + 8) != 0x10000 || BitConverter.ToUInt32(bytes, h + 12) != 92 ||
                BitConverter.ToUInt32(bytes, h + 20) != 0) throw new InvalidDataException("GPT header version/size/reserved invalid");
            byte[] header = new byte[92]; Buffer.BlockCopy(bytes, h, header, 0, 92);
            uint stored = BitConverter.ToUInt32(header, 16); Array.Clear(header, 16, 4);
            if (Crc(header, 0, 92) != stored) throw new InvalidDataException("GPT header CRC32 mismatch");
            if (BitConverter.ToUInt64(bytes, h + 24) != (primary ? 1UL : Safety.TotalSectors - 1) ||
                BitConverter.ToUInt64(bytes, h + 32) != (primary ? Safety.TotalSectors - 1 : 1UL) ||
                BitConverter.ToUInt64(bytes, h + 40) != 34 || BitConverter.ToUInt64(bytes, h + 48) != Safety.BackupStart - 1 ||
                BitConverter.ToUInt64(bytes, h + 72) != (primary ? 2UL : Safety.BackupStart) ||
                BitConverter.ToUInt32(bytes, h + 80) != 128 || BitConverter.ToUInt32(bytes, h + 84) != 128)
                throw new InvalidDataException("GPT geometry does not match fixed 60620800-sector disk");
            if (Crc(bytes, a, 16384) != BitConverter.ToUInt32(bytes, h + 88)) throw new InvalidDataException("GPT partition array CRC32 mismatch");
            // Stock Rockchip MBR uses 0xFFFFFFFF, not the physical sector count.
            uint mbrCount = primary ? BitConverter.ToUInt32(bytes, 458) : 0;
            if (primary && (bytes[510] != 0x55 || bytes[511] != 0xAA || bytes[450] != 0xEE ||
                BitConverter.ToUInt32(bytes, 454) != 1 || (mbrCount != Safety.TotalSectors - 1 && mbrCount != uint.MaxValue)))
                throw new InvalidDataException("GPT protective MBR invalid");
            List<ulong[]> ranges = new List<ulong[]>();
            for (int i = 0; i < 128; i++)
            {
                int off = a + i * 128;
                bool used = false; for (int j = 0; j < 16; j++) used |= bytes[off + j] != 0;
                if (!used) continue;
                ulong first = BitConverter.ToUInt64(bytes, off + 32), last = BitConverter.ToUInt64(bytes, off + 40);
                if (first < 0x2000 || last < first || last >= Safety.BackupStart)
                    throw new InvalidDataException("GPT partition intrudes into IDB or lies outside usable disk");
                foreach (ulong[] r in ranges) if (first <= r[1] && last >= r[0]) throw new InvalidDataException("GPT partitions overlap");
                ranges.Add(new ulong[] { first, last });
            }
        }

        public static void ValidatePair(byte[] primary, byte[] backup)
        {
            for (int i = 0; i < 16384; i++) if (primary[1024 + i] != backup[i]) throw new InvalidDataException("GPT arrays differ");
            for (int i = 0; i < 16; i++) if (primary[568 + i] != backup[16440 + i]) throw new InvalidDataException("GPT disk GUIDs differ");
        }
    }

    internal sealed class Partition
    {
        public string Name;
        public ulong Start, Sectors;
    }

    internal sealed class SplInfo
    {
        public uint IdBLba;
        public ulong Start, Sectors;
        public string Sha256;
    }

    internal static class IdB
    {
        // On-disk bytes 3B-8C-DC-FC; BitConverter reads the little-endian value FCDC8C3B.
        public const uint EncryptedHeaderMagic = 0xFCDC8C3Bu;
        // Stock RK3308 IDB sector 0 is encrypted. DDR at sector 4 is plain RK33.
        private static readonly byte[] RkRc4Key =
            { 0x7c, 0x4e, 0x03, 0x04, 0x55, 0x05, 0x09, 0x07,
              0x2d, 0x2c, 0x7b, 0x38, 0x17, 0x0d, 0x17, 0x11 };

        public static byte[] ContinuousRc4(byte[] input)
        {
            byte[] state = new byte[256], output = new byte[input.Length];
            for (int n = 0; n < 256; n++) state[n] = (byte)n;
            int j = 0;
            for (int n = 0; n < 256; n++)
            {
                j = (j + state[n] + RkRc4Key[n % RkRc4Key.Length]) & 255;
                byte t = state[n]; state[n] = state[j]; state[j] = t;
            }
            int i = 0; j = 0;
            for (int n = 0; n < input.Length; n++)
            {
                i = (i + 1) & 255; j = (j + state[i]) & 255;
                byte t = state[i]; state[i] = state[j]; state[j] = t;
                output[n] = (byte)(input[n] ^ state[(state[i] + state[j]) & 255]);
            }
            return output;
        }

        public static byte[] ExtractStockDdr(byte[] head, out uint idbLba)
        {
            if (head.Length < 4 * 1024 * 1024)
                throw new InvalidDataException("IDB extraction requires the complete LBA 0..0x1FFF (4 MiB) backup");
            // Prefer original LBA 64; scan remaining standard IDB sectors for a valid redundant copy.
            for (int lba = 64; lba < 0x2000; lba++)
            {
                int offset = lba * 512;
                uint magic = BitConverter.ToUInt32(head, offset);
                if (magic != EncryptedHeaderMagic && magic != 0x0FF0AA55u) continue;
                byte[] sector = new byte[512];
                Buffer.BlockCopy(head, offset, sector, 0, sector.Length);
                if (magic == EncryptedHeaderMagic) sector = ContinuousRc4(sector);
                if (BitConverter.ToUInt32(sector, 0) != 0x0FF0AA55u) continue;
                int codeSec = BitConverter.ToUInt16(sector, 506);
                int totalSec = BitConverter.ToUInt16(sector, 508);
                if (codeSec == 0 || totalSec < codeSec || lba + 4 + totalSec > 0x2000) continue;
                int ddrOffset = (lba + 4) * 512, length = codeSec * 512;
                if (Encoding.ASCII.GetString(head, ddrOffset, 4) != "RK33") continue;
                byte[] plain = new byte[length];
                Buffer.BlockCopy(head, ddrOffset, plain, 0, length);
                idbLba = (uint)lba;
                return ContinuousRc4(plain); // ONE continuous stream, not restarted per sector.
            }
            throw new InvalidDataException("No valid RK3308 IDB/sector-4 RK33 DDR found in LBA 64..0x1FFF");
        }

        public static string IdentifyImage(byte[] prefix)
        {
            string four = prefix.Length >= 4 ? Encoding.ASCII.GetString(prefix, 0, 4) : "";
            if (four == "ROCK" || four == "RK33") return "Rockchip " + four + " loader image";
            if (prefix.Length >= 8 && Encoding.ASCII.GetString(prefix, 0, 8) == "LOADER  ")
                return "LOADER container (written verbatim at the explicitly selected target)";
            if (prefix.Length >= 4 && prefix[0] == 0xD0 && prefix[1] == 0x0D && prefix[2] == 0xFE && prefix[3] == 0xED)
                return "FIT image";
            if (prefix.Length >= 4 && BitConverter.ToUInt32(prefix, 0) == EncryptedHeaderMagic)
                return "Rockchip encrypted IDB image";
            return "Raw partition image";
        }

        public static SplInfo FindSpl(byte[] region, uint firstLba)
        {
            for (int offset = 0; offset + 512 <= region.Length; offset += 512)
            {
                uint lba = firstLba + (uint)(offset / 512);
                if (lba < 64 || lba > 0x1FFF) continue;
                uint magic = BitConverter.ToUInt32(region, offset);
                if (magic != EncryptedHeaderMagic && magic != 0x0FF0AA55u) continue;
                byte[] sector = new byte[512]; Buffer.BlockCopy(region, offset, sector, 0, 512);
                if (magic == EncryptedHeaderMagic) sector = ContinuousRc4(sector);
                if (BitConverter.ToUInt32(sector, 0) != 0x0FF0AA55u) continue;
                int codeSec = BitConverter.ToUInt16(sector, 506), totalSec = BitConverter.ToUInt16(sector, 508);
                if (codeSec == 0 || totalSec <= codeSec || lba + 4 + totalSec > 0x2000 ||
                    offset + (4 + totalSec) * 512 > region.Length) continue;
                int start = offset + (4 + codeSec) * 512, length = (totalSec - codeSec) * 512;
                byte[] spl = new byte[length]; Buffer.BlockCopy(region, start, spl, 0, length);
                return new SplInfo { IdBLba = lba, Start = lba + 4UL + (ulong)codeSec,
                    Sectors = (ulong)(totalSec - codeSec), Sha256 = FlashPlan.HexHash(spl) };
            }
            throw new InvalidDataException("No complete Rockchip IDB SPL payload found in the supplied region");
        }

        public static bool ShouldSkip(bool requested, bool idbRange, string expectedHash, string actualHash)
        {
            return requested && idbRange && !string.IsNullOrEmpty(expectedHash) &&
                string.Equals(expectedHash, actualHash, StringComparison.OrdinalIgnoreCase);
        }
    }

    internal static class DdrSelection
    {
        public static string FindStock(string executableDirectory, string inputDirectory, string backupDirectory)
        {
            foreach (string dir in new string[] { inputDirectory, backupDirectory, executableDirectory })
            {
                if (string.IsNullOrWhiteSpace(dir)) continue;
                string path = Path.Combine(dir, "ddr_stock_v129.bin");
                if (File.Exists(path)) return Path.GetFullPath(path);
            }
            return null;
        }

        public static string Select(bool external, string stockPath, string externalPath)
        {
            string selected = external ? externalPath : stockPath;
            if (string.IsNullOrWhiteSpace(selected) || !File.Exists(selected))
                throw new FileNotFoundException(external ? "Select external 0x0471 DDR file" : "Stock DDR missing; extract this device's IDB first or select external DDR", selected);
            return Path.GetFullPath(selected);
        }

        public static byte[] ReadRamFile(string path, Logger log)
        {
            FileInfo info = new FileInfo(path);
            if (info.Length == 0)
                throw new InvalidDataException("RAM payload is empty: " + path);
            byte[] bytes = File.ReadAllBytes(path);
            log.Info("RAM payload " + path + " SHA256=" + FlashPlan.HexHash(bytes));
            return bytes;
        }
    }

    internal sealed class FlashPlan : IDisposable
    {
        public readonly List<Entry> Entries = new List<Entry>();
        public string DdrPath, UsbplugPath;

        public static FlashPlan Single(string image, ulong lba, ulong maxSectors, bool allowTrust, bool idbUnlocked, Logger log, bool allowIdbComparison = false)
        {
            Dictionary<string, object> row = new Dictionary<string, object>();
            row["name"] = Path.GetFileName(image);
            row["kind"] = lba >= 34 && lba <= 0x1FFF ? "idb" : "partition";
            row["image"] = Path.GetFullPath(image);
            row["start_lba"] = lba.ToString(CultureInfo.InvariantCulture);
            row["max_sectors"] = maxSectors.ToString(CultureInfo.InvariantCulture);
            row["allow_trust"] = allowTrust;
            Dictionary<string, object> data = new Dictionary<string, object>();
            data["entries"] = new object[] { row };
            FlashPlan result = new FlashPlan();
            try { result.Preflight(data, Path.GetDirectoryName(Path.GetFullPath(image)), idbUnlocked, allowIdbComparison, log); return result; }
            catch { result.Dispose(); throw; }
        }

        public static string Hash(Stream stream)
        {
            stream.Position = 0;
            using (SHA256 sha = SHA256.Create()) return Hex(sha.ComputeHash(stream));
        }
        public static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }
        private static string Text(Dictionary<string, object> d, string key, string fallback)
        {
            object v; if (!d.TryGetValue(key, out v)) return fallback;
            if (!(v is string) || string.IsNullOrWhiteSpace((string)v)) throw new InvalidDataException("Expected nonempty string: " + key);
            return (string)v;
        }
        private static ulong Number(Dictionary<string, object> d, string key, ulong fallback)
        {
            object v; if (!d.TryGetValue(key, out v)) return fallback;
            string s = v as string;
            if (s != null && s.StartsWith("0x", StringComparison.OrdinalIgnoreCase)) return ulong.Parse(s.Substring(2), NumberStyles.HexNumber);
            if (!(v is int) && !(v is long) && !(v is decimal) && s == null) throw new InvalidDataException("Expected integer: " + key);
            ulong result;
            if (!ulong.TryParse(Convert.ToString(v, CultureInfo.InvariantCulture), NumberStyles.None, CultureInfo.InvariantCulture, out result))
                throw new InvalidDataException("Invalid unsigned integer: " + key);
            return result;
        }
        private static bool Flag(Dictionary<string, object> d, string key)
        {
            object v; if (!d.TryGetValue(key, out v)) return false;
            if (!(v is bool)) throw new InvalidDataException("Expected boolean: " + key);
            return (bool)v;
        }
        private static void Keys(Dictionary<string, object> d, string[] allowed)
        {
            foreach (string key in d.Keys) if (Array.IndexOf(allowed, key) < 0) throw new InvalidDataException("Unknown JSON key: " + key);
        }
        private static string Resolve(string dir, string path) { return Path.GetFullPath(Path.Combine(dir, path)); }

        public static FlashPlan Load(string path, bool idbUnlocked, Logger log, bool allowIdbComparison = false)
        {
            JavaScriptSerializer json = new JavaScriptSerializer(); json.MaxJsonLength = 1024 * 1024;
            Dictionary<string, object> plan = json.DeserializeObject(File.ReadAllText(path, Encoding.UTF8)) as Dictionary<string, object>;
            if (plan == null) throw new InvalidDataException("Plan must be a JSON object");
            Keys(plan, new string[] { "version", "total_sectors", "description", "ddr", "usbplug", "build_gpt", "entries", "warnings" });
            if (Number(plan, "version", 0) != 1 || Number(plan, "total_sectors", 0) != Safety.TotalSectors)
                throw new InvalidDataException("Plan requires version=1 and total_sectors=60620800");
            if (Flag(plan, "build_gpt"))
                throw new InvalidDataException("build_gpt=true is obsolete; supply explicit primary/backup GPT images");
            FlashPlan result = new FlashPlan();
            try
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(path));
                string ddr = Text(plan, "ddr", null), plug = Text(plan, "usbplug", null);
                result.DdrPath = ddr == null ? null : Resolve(dir, ddr);
                result.UsbplugPath = plug == null ? null : Resolve(dir, plug);
                result.Preflight(plan, dir, idbUnlocked, allowIdbComparison, log);
                object warnings;
                if (plan.TryGetValue("warnings", out warnings))
                {
                    object[] ws = warnings as object[];
                    if (ws == null) throw new InvalidDataException("warnings must be an array");
                    foreach (object warning in ws)
                    {
                        if (!(warning is string)) throw new InvalidDataException("warning must be a string");
                        log.Info("WARNING: " + warning);
                    }
                }
                return result;
            }
            catch { result.Dispose(); throw; }
        }

        private static void CheckSourceRange(ulong start, ulong count, string kind, bool allowTrust,
            bool wholeEntry, bool idbUnlocked, bool allowIdbComparison)
        {
            Safety.CheckRange(start, count, kind, allowTrust, wholeEntry,
                idbUnlocked || (allowIdbComparison && Safety.IsIdbRange(start, count)));
        }

        private void Preflight(Dictionary<string, object> plan, string dir, bool idbUnlocked, bool allowIdbComparison, Logger log)
        {
            object obj; object[] rows;
            if (!plan.TryGetValue("entries", out obj) || (rows = obj as object[]) == null || rows.Length == 0)
                throw new InvalidDataException("Plan entries must be a nonempty array");
            foreach (object row in rows)
            {
                Dictionary<string, object> d = row as Dictionary<string, object>;
                if (d == null) throw new InvalidDataException("Entry must be a JSON object");
                Keys(d, new string[] { "name", "kind", "image", "start_lba", "sectors", "max_sectors", "sha256", "allow_trust" });
                Entry e = new Entry(); Entries.Add(e);
                e.Name = Text(d, "name", null); e.Kind = Text(d, "kind", null);
                string image = Text(d, "image", null);
                if (e.Name == null || image == null || !d.ContainsKey("start_lba")) throw new InvalidDataException("Entry requires name, kind, image, start_lba");
                e.Image = Resolve(dir, image); e.Start = Number(d, "start_lba", Safety.TotalSectors);
                e.Sectors = Number(d, "sectors", 0); e.MaxSectors = Number(d, "max_sectors", 0);
                e.AllowTrust = Flag(d, "allow_trust"); e.Sha256 = Text(d, "sha256", null);
                // Reject forbidden explicit ranges before even generating or opening images.
                CheckSourceRange(e.Start, e.Sectors == 0 ? 1UL : e.Sectors, e.Kind, e.AllowTrust, e.Sectors != 0, idbUnlocked, allowIdbComparison);
                if (e.MaxSectors != 0) CheckSourceRange(e.Start, e.MaxSectors, e.Kind, e.AllowTrust, false, idbUnlocked, allowIdbComparison);
            }
            foreach (Entry e in Entries)
            {
                e.Stream = new FileStream(e.Image, FileMode.Open, FileAccess.Read, FileShare.Read, 1024 * 1024);
                e.ImageBytes = e.Stream.Length;
                if (e.ImageBytes == 0) throw new InvalidDataException("Empty image: " + e.Image);
                ulong actual = ((ulong)e.ImageBytes + 511) / 512;
                if (e.Sectors == 0) e.Sectors = actual;
                if (e.Sectors != actual) throw new InvalidDataException("sectors must equal image length rounded up to 512: " + e.Name);
                if (e.MaxSectors != 0 && e.Sectors > e.MaxSectors) throw new InvalidDataException("Image exceeds partition max_sectors: " + e.Name);
                CheckSourceRange(e.Start, e.Sectors, e.Kind, e.AllowTrust, true, idbUnlocked, allowIdbComparison);
                byte[] first = new byte[4]; ReadImage(e, 0, first, first.Length);
                if (BitConverter.ToUInt32(first, 0) == 0xED26FF3A) throw new InvalidDataException("Android sparse image is unsupported; convert to raw: " + e.Image);
                byte[] prefix = new byte[8]; ReadImage(e, 0, prefix, prefix.Length);
                log.Info(e.Name + ": " + IdB.IdentifyImage(prefix));
                string hash = Hash(e.Stream);
                if (e.Sha256 != null && !string.Equals(hash, e.Sha256, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("SHA256 mismatch: " + e.Image + " actual=" + hash);
                e.Sha256 = hash;
                if (e.Kind == "gpt_primary" || e.Kind == "gpt_backup")
                {
                    if (e.ImageBytes != (e.Kind == "gpt_primary" ? 34L : 33L) * 512)
                        throw new InvalidDataException("GPT image length mismatch");
                    e.GptBytes = new byte[e.ImageBytes]; e.Stream.Position = 0;
                    ReadImage(e, 0, e.GptBytes, e.GptBytes.Length);
                    Gpt.Validate(e.GptBytes, e.Kind == "gpt_primary"); e.GptValidated = true;
                    log.Info("GPT EFI PART/header CRC32/array CRC32 verified: " + e.Name);
                }
                e.Validated = true;
                log.Info(string.Format("PLAN {0} kind={1} LBA={2}..{3} sectors={4} bytes={5} SHA256={6} allow_trust={7}",
                    e.Name, e.Kind, e.Start, e.Start + e.Sectors - 1, e.Sectors, e.ImageBytes, hash, e.AllowTrust));
            }
            Entry primary = null, backup = null;
            for (int i = 0; i < Entries.Count; i++)
            {
                Entry e = Entries[i];
                if (e.Kind == "gpt_primary") primary = e;
                if (e.Kind == "gpt_backup") backup = e;
                for (int j = 0; j < i; j++)
                    if (Safety.Overlaps(e.Start, e.Sectors, Entries[j].Start, Entries[j].Start + Entries[j].Sectors - 1))
                        throw new InvalidDataException("Plan entries overlap: " + e.Name + " / " + Entries[j].Name);
            }
            if (primary != null || backup != null)
            {
                if (primary == null || backup == null) throw new InvalidDataException("Plan must provide both primary and backup GPT images");
                Gpt.ValidatePair(primary.GptBytes, backup.GptBytes); log.Info("GPT primary/backup arrays and disk GUID match");
                // GPT is committed last, after payloads; backup before primary.
                Entries.Remove(primary); Entries.Remove(backup); Entries.Add(backup); Entries.Add(primary);
            }
            log.Info("Preflight PASSED. IDB guard " + (idbUnlocked ? "EXPLICITLY UNLOCKED" : "ON") + ". No USB has been opened.");
            if (allowIdbComparison && !idbUnlocked)
                log.Info("IDB candidates are comparison-only: live SPL SHA256 match (or exact IDB match for unparsed raw images) is required to skip; mismatches remain blocked before any write.");
        }

        public static string HexHash(byte[] bytes) { using (SHA256 sha = SHA256.Create()) return Hex(sha.ComputeHash(bytes)); }

        public static void ReadImage(Entry e, ulong byteOffset, byte[] buf, int count)
        {
            Array.Clear(buf, 0, count);
            if (byteOffset >= (ulong)e.ImageBytes) return;
            e.Stream.Position = checked((long)byteOffset);
            int needed = (int)Math.Min((ulong)count, (ulong)e.ImageBytes - byteOffset), done = 0;
            while (done < needed)
            {
                int got = e.Stream.Read(buf, done, needed - done);
                if (got <= 0) throw new EndOfStreamException("Image changed/truncated: " + e.Image);
                done += got;
            }
        }

        public void Dispose() { foreach (Entry entry in Entries) entry.Dispose(); }
    }

    internal static class RockUsb
    {
        public static byte[] ReadRegion(RockusbDevice device, uint lba, ulong sectors)
        {
            byte[] result = new byte[checked((int)(sectors * 512))], buffer = new byte[65536];
            for (ulong done = 0; done < sectors; )
            {
                ushort count = (ushort)Math.Min(128UL, sectors - done);
                device.ReadLba(checked((uint)(lba + done)), count, buffer, 15000);
                Buffer.BlockCopy(buffer, 0, result, checked((int)(done * 512)), count * 512);
                done += count;
            }
            return result;
        }

        private static List<string> Enumerate(Guid guid)
        {
            List<string> results = new List<string>();
            IntPtr info = Native.SetupDiGetClassDevs(ref guid, IntPtr.Zero, IntPtr.Zero, Native.DIGCF_PRESENT | Native.DIGCF_DEVICEINTERFACE);
            if (info == Native.INVALID_HANDLE_VALUE) return results;
            try
            {
                for (uint i = 0; ; i++)
                {
                    Native.SP_DEVICE_INTERFACE_DATA data = new Native.SP_DEVICE_INTERFACE_DATA();
                    data.cbSize = (uint)Marshal.SizeOf(typeof(Native.SP_DEVICE_INTERFACE_DATA));
                    if (!Native.SetupDiEnumDeviceInterfaces(info, IntPtr.Zero, ref guid, i, ref data)) break;
                    uint size; Native.SetupDiGetDeviceInterfaceDetail(info, ref data, IntPtr.Zero, 0, out size, IntPtr.Zero);
                    if (size == 0) continue;
                    IntPtr detail = Marshal.AllocHGlobal((int)size);
                    try
                    {
                        Marshal.WriteInt32(detail, IntPtr.Size == 8 ? 8 : 6);
                        uint unused;
                        if (Native.SetupDiGetDeviceInterfaceDetail(info, ref data, detail, size, out unused, IntPtr.Zero))
                            results.Add(Marshal.PtrToStringUni(new IntPtr(detail.ToInt64() + 4)));
                    }
                    finally { Marshal.FreeHGlobal(detail); }
                }
            }
            finally { Native.SetupDiDestroyDeviceInfoList(info); }
            return results;
        }

        public static string Find(string pid)
        {
            List<string> paths = Enumerate(Native.GUID_DEVINTERFACE_USB_DEVICE); paths.AddRange(Enumerate(Native.GUID_ROCKUSB_ALT));
            HashSet<string> unique = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string p in paths)
            {
                string low = p.ToLowerInvariant();
                if (low.Contains("vid_2207") && (low.Contains("pid_330d") || low.Contains("pid_330e"))) unique.Add(p);
            }
            // Two interface GUIDs can represent the same physical USB serial. Collapse only identical serial identities.
            Dictionary<string, string> devices = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (string p in unique)
            {
                int last = p.LastIndexOf('#'); string identity = last >= 0 ? p.Substring(0, last) : p;
                if (!devices.ContainsKey(identity)) devices.Add(identity, p);
            }
            if (devices.Count > 1) throw new IOException("FATAL: multiple RK3308 devices; connect exactly one");
            foreach (string p in devices.Values) if (pid == null || p.ToLowerInvariant().Contains(pid)) return p;
            return null;
        }

        private static string WaitPath(string pid, int seconds)
        {
            Stopwatch sw = Stopwatch.StartNew();
            while (sw.Elapsed.TotalSeconds < seconds) { string p = Find(pid); if (p != null) return p; Thread.Sleep(300); }
            throw new IOException("Timed out waiting for VID_2207 " + (pid ?? "PID_330D/PID_330E") + "; install rockusb.sys and enter Loader");
        }

        public static RockusbDevice Connect(byte[] ddr, byte[] plug, Logger log, bool idbUnlocked, bool acceptStockLoader)
        {
            string path = WaitPath(null, 120); log.Info("USB device: " + path);
            RockusbDevice dev = null;
            try
            {
                dev = new RockusbDevice(path, idbUnlocked); dev.Open(false);
                // Distinguish U-Boot Loader (PID_330D), already-loaded RAM usbplug (PID_330E + TUR ok), and raw Maskrom (PID_330E + TUR fails).
                bool isLoader = path.ToLowerInvariant().Contains("pid_330d");
                if (isLoader && acceptStockLoader)
                {
                    dev.TestUnitReady(2500); dev.CheckExactCapacity(log);
                    log.Info("Using factory Loader read-only for initial IDB/DDR extraction.");
                    return dev;
                }
                if (!isLoader && dev.PipesOpen)
                {
                    bool alreadyUsbplug = false;
                    try { dev.TestUnitReady(2500); dev.CheckExactCapacity(log); alreadyUsbplug = true; }
                    catch (InvalidOperationException) { throw; }
                    catch (IOException) { } catch (TimeoutException) { }
                    if (alreadyUsbplug)
                    {
                        log.Info("Device is already running RAM usbplug with verified capacity; proceeding directly.");
                        return dev;
                    }
                }
                if (ddr == null || plug == null)
                    throw new InvalidOperationException("Maskrom/RAM Loader requires selected 0x0471 DDR and 0x0472 usbplug files. For first backup enter factory Loader (PID_330D), or select external DDR.");
                if (isLoader)
                {
                    log.Info("Switching Loader to volatile Maskrom: 0xFF subcode=3; no IDB write");
                    dev.SwitchLoaderToMaskromVolatile(3000); dev.Dispose(); dev = null;
                    Thread.Sleep(1500); path = WaitPath("pid_330e", 20);
                    dev = new RockusbDevice(path, idbUnlocked); dev.OpenControlOnly();
                }
                log.Info("RAM-only selected DDR 0x0471"); dev.BootRomDownloadRamOnly(0x0471, ddr, log);
                Thread.Sleep(250);
                log.Info("RAM-only nolimit usbplug 0x0472"); dev.BootRomDownloadRamOnly(0x0472, plug, log);
                dev.Dispose(); dev = null; Thread.Sleep(1000);
                Stopwatch ready = Stopwatch.StartNew(); Exception last = null;
                while (ready.Elapsed.TotalSeconds < 20)
                {
                    path = Find(null);
                    if (path != null)
                    {
                        dev = new RockusbDevice(path, idbUnlocked);
                        try { dev.Open(true); dev.TestUnitReady(2000); dev.CheckExactCapacity(log); return dev; }
                        catch (InvalidOperationException) { throw; }
                        catch (IOException ex) { last = ex; dev.Dispose(); dev = null; }
                        catch (TimeoutException ex) { last = ex; dev.Dispose(); dev = null; }
                    }
                    Thread.Sleep(400);
                }
                throw new IOException("RAM usbplug not ready: " + (last == null ? "no device" : last.Message));
            }
            catch { if (dev != null) dev.Dispose(); throw; }
        }

        private static void Progress(Logger log, Action<string,ulong,ulong,double> progress, string operation, Entry e, ulong done, ulong total, Stopwatch sw, ref long last)
        {
            if (sw.ElapsedMilliseconds - last < 200 && done != total) return;
            last = sw.ElapsedMilliseconds;
            double speed = done * 512.0 / 1048576 / Math.Max(sw.Elapsed.TotalSeconds, 0.001);
            if (progress != null) progress(operation + " " + e.Name, done, total, speed);
            if (done != total && sw.ElapsedMilliseconds % 1000 >= 200) return;
            log.Info(string.Format(CultureInfo.InvariantCulture, "{0} {1}: {2:F1}% {3}/{4} sectors {5:F1} MiB/s ETA {6:F0}s",
                operation, e.Name, done * 100.0 / total, done, total, speed, (total - done) * 512.0 / 1048576 / Math.Max(speed, 0.001)));
        }

        public static void WriteEntry(RockusbDevice dev, Entry e, Logger log, Action<string,ulong,ulong,double> progress)
        {
            byte[] buf = new byte[65536]; Stopwatch sw = Stopwatch.StartNew(); long last = 0;
            using (SHA256 sha = SHA256.Create())
            {
                for (ulong offset = 0; offset < e.Sectors; )
                {
                    ushort count = (ushort)Math.Min(128UL, e.Sectors - offset);
                    int n = count * 512; FlashPlan.ReadImage(e, offset * 512, buf, n);
                    int imageN = (int)Math.Min((ulong)n, (ulong)e.ImageBytes > offset * 512 ? (ulong)e.ImageBytes - offset * 512 : 0);
                    sha.TransformBlock(buf, 0, imageN, buf, 0);
                    dev.WriteLba(e, offset, count, buf); offset += count;
                    Progress(log, progress, "WRITE", e, offset, e.Sectors, sw, ref last);
                }
                sha.TransformFinalBlock(new byte[0], 0, 0);
                if (FlashPlan.Hex(sha.Hash) != e.Sha256) throw new IOException("Input image changed during write: " + e.Name);
            }
        }

        public static void VerifyEntry(RockusbDevice dev, Entry e, Logger log, Action<string,ulong,ulong,double> progress)
        {
            ulong start = 0, count = e.Sectors;
            byte[] expected = new byte[65536], actual = new byte[65536];
            Stopwatch sw = Stopwatch.StartNew(); long last = 0;
            using (SHA256 local = SHA256.Create()) using (SHA256 remote = SHA256.Create())
            {
                for (ulong done = 0; done < count; )
                {
                    ushort n = (ushort)Math.Min(128UL, count - done); int bytes = n * 512;
                    FlashPlan.ReadImage(e, (start + done) * 512, expected, bytes);
                    dev.ReadLba(checked((uint)(e.Start + start + done)), n, actual, 15000);
                    local.TransformBlock(expected, 0, bytes, expected, 0); remote.TransformBlock(actual, 0, bytes, actual, 0);
                    done += n; Progress(log, progress, "READBACK", e, done, count, sw, ref last);
                }
                local.TransformFinalBlock(new byte[0], 0, 0); remote.TransformFinalBlock(new byte[0], 0, 0);
                string wanted = FlashPlan.Hex(local.Hash), got = FlashPlan.Hex(remote.Hash);
                if (wanted != got) throw new IOException("FATAL: readback SHA256 mismatch: " + e.Name + " relative LBA=" + start + " expected=" + wanted + " actual=" + got);
                log.Info("VERIFIED " + e.Name + " relative LBA=" + start + " sectors=" + count + " SHA256(padded)=" + got);
            }
        }

    }
}
