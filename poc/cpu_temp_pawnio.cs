// CPU temperature reader for Windows, backed by the signed PawnIO driver.
//
// How it works (same approach as LibreHardwareMonitor and Linux k10temp):
//   1. Open the PawnIO device: \\?\GLOBALROOT\Device\PawnIO
//   2. Load the official signed module AMDFamily17.bin (LGPL-2.1, embedded in this exe)
//   3. Call module function "ioctl_read_smn" at SMN offset 0x00059800 (THM_TCON_CUR_TMP)
//   4. Decode Tctl/Tdie: bits [31:21] are temperature in 1/8 degC
//      Tctl = (raw >> 21) * 125 / 1000.0
//      if RANGE_SEL (bit 19) is set or TJ_SEL (bits 17:16) == 0b11: Tctl -= 49.0
//   Only read-only queries are issued; no SMN/MSR writes, no system settings changed.
//
// Build: powershell -File poc\build_pawnio.ps1   (or poc\build_pawnio.cmd)
// Usage: cpu_temp_pawnio.exe [interval_ms] [count] [--out file]
//   interval_ms  sampling period, default 1000
//   count        number of samples, default 0 (until Ctrl+C)
//   --out file   also atomically write "<unix_time> <temp_C>" to this file each sample

using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using System.Threading;

internal static class CpuTempPawnIo
{
    private const uint DEVICE_TYPE = 41394u << 16;
    private const uint IOCTL_LOAD_BINARY = DEVICE_TYPE | (0x821u << 2);
    private const uint IOCTL_EXECUTE = DEVICE_TYPE | (0x841u << 2);
    private const int FN_NAME_LENGTH = 32;

    private const uint SMN_THM_TCON_CUR_TMP = 0x00059800u;
    private const uint TEMP_RANGE_SEL = 0x80000u;
    private const uint TEMP_TJ_SEL = 0x30000u;

    private const uint GENERIC_READ_WRITE = 0xC0000000u;
    private const uint FILE_SHARE_READ_WRITE = 0x3u;
    private const uint OPEN_EXISTING = 3u;

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateFileW(string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(IntPtr hDevice, uint dwIoControlCode, byte[] lpInBuffer,
        uint nInBufferSize, byte[] lpOutBuffer, uint nOutBufferSize, out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr hObject);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateMutexW(IntPtr lpMutexAttributes, bool bInitialOwner, string lpName);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr OpenMutexW(uint dwDesiredAccess, bool bInheritHandle, string lpName);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool ReleaseMutex(IntPtr hMutex);

    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr OpenSCManagerW(string lpMachineName, string lpDatabaseName, uint dwDesiredAccess);

    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr OpenServiceW(IntPtr hSCManager, string lpServiceName, uint dwDesiredAccess);

    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool StartServiceW(IntPtr hService, uint dwNumServiceArgs, IntPtr lpServiceArgVectors);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool CloseServiceHandle(IntPtr hSCObject);

    private static IntPtr INVALID_HANDLE { get { return new IntPtr(-1); } }

    // ------------------------------------------------------------------ PawnIO

    private sealed class PawnIoModule : IDisposable
    {
        private IntPtr _handle;

        private PawnIoModule(IntPtr handle)
        {
            _handle = handle;
        }

        public static PawnIoModule OpenAndLoad(byte[] blob)
        {
            IntPtr h = TryOpenDevice();
            if (h == INVALID_HANDLE || h == IntPtr.Zero)
            {
                int err = Marshal.GetLastWin32Error();
                TryStartDriverService();
                h = TryOpenDevice();
                if (h == INVALID_HANDLE || h == IntPtr.Zero)
                {
                    int err2 = Marshal.GetLastWin32Error();
                    throw new IOException("cannot open PawnIO device (Win32 error " + err2 + "): " +
                        DescribeOpenError(err2) + " [first attempt error " + err + "]");
                }
            }

            uint returned;
            if (!DeviceIoControl(h, IOCTL_LOAD_BINARY, blob, (uint)blob.Length, null, 0, out returned, IntPtr.Zero))
            {
                int err = Marshal.GetLastWin32Error();
                CloseHandle(h);
                throw new IOException("cannot load PawnIO module AMDFamily17.bin (Win32 error " + err + ")");
            }

            return new PawnIoModule(h);
        }

        private static IntPtr TryOpenDevice()
        {
            return CreateFileW(@"\\?\GLOBALROOT\Device\PawnIO", GENERIC_READ_WRITE, FILE_SHARE_READ_WRITE,
                IntPtr.Zero, OPEN_EXISTING, 0x80, IntPtr.Zero);
        }

        private static void TryStartDriverService()
        {
            IntPtr scm = OpenSCManagerW(null, null, 0x1); // SC_MANAGER_CONNECT
            if (scm == IntPtr.Zero || scm == INVALID_HANDLE)
            {
                return;
            }
            try
            {
                IntPtr svc = OpenServiceW(scm, "PawnIO", 0x10); // SERVICE_START
                if (svc == IntPtr.Zero || svc == INVALID_HANDLE)
                {
                    return;
                }
                try
                {
                    StartServiceW(svc, 0, IntPtr.Zero);
                }
                finally
                {
                    CloseServiceHandle(svc);
                }
            }
            finally
            {
                CloseServiceHandle(scm);
            }
            Thread.Sleep(500);
        }

        private static string DescribeOpenError(int err)
        {
            if (err == 5)
            {
                return "access denied - PawnIO device is restricted to administrators by default";
            }
            if (err == 2 || err == 3)
            {
                return "PawnIO driver is not installed or its service could not be started";
            }
            if (err == 577)
            {
                return "PawnIO driver could not start (signature or driver blocked)";
            }
            return "see Win32 error code";
        }

        public ulong[] Execute(string name, ulong[] input, int outCount)
        {
            byte[] inbuf = new byte[FN_NAME_LENGTH + input.Length * 8];
            byte[] nb = Encoding.ASCII.GetBytes(name);
            int n = Math.Min(nb.Length, FN_NAME_LENGTH - 1);
            Array.Copy(nb, 0, inbuf, 0, n);
            for (int i = 0; i < input.Length; i++)
            {
                byte[] arg = BitConverter.GetBytes(input[i]);
                Array.Copy(arg, 0, inbuf, FN_NAME_LENGTH + i * 8, 8);
            }

            byte[] outbuf = new byte[outCount * 8];
            uint returned;
            bool ok = DeviceIoControl(_handle, IOCTL_EXECUTE, inbuf, (uint)inbuf.Length,
                outbuf, (uint)outbuf.Length, out returned, IntPtr.Zero);
            if (!ok || returned < (uint)(outCount * 8))
            {
                throw new IOException("PawnIO execute " + name + " failed (Win32 error " +
                    Marshal.GetLastWin32Error() + ", bytes returned " + returned + ")");
            }

            ulong[] result = new ulong[outCount];
            for (int i = 0; i < outCount; i++)
            {
                result[i] = BitConverter.ToUInt64(outbuf, i * 8);
            }
            return result;
        }

        public uint ReadSmn(uint offset)
        {
            ulong[] r = Execute("ioctl_read_smn", new ulong[] { (ulong)offset }, 1);
            return (uint)r[0];
        }

        public void Dispose()
        {
            if (_handle != IntPtr.Zero && _handle != INVALID_HANDLE)
            {
                CloseHandle(_handle);
                _handle = IntPtr.Zero;
            }
        }
    }

    // ------------------------------------------------------------------ PCI mutex
    // Other monitoring tools (HWiNFO, LHM, ...) take the Global\Access_PCI mutex while
    // touching PCI config space; SMN reads go through the same path. Cooperate if we can.

    private sealed class PciMutex : IDisposable
    {
        private IntPtr _handle;

        private PciMutex(IntPtr handle)
        {
            _handle = handle;
        }

        public static PciMutex Open()
        {
            IntPtr h = CreateMutexW(IntPtr.Zero, false, "Global\\Access_PCI");
            if (h == IntPtr.Zero || h == INVALID_HANDLE)
            {
                h = OpenMutexW(0x00100000u | 0x0001u, false, "Global\\Access_PCI"); // SYNCHRONIZE
            }
            if (h == IntPtr.Zero || h == INVALID_HANDLE)
            {
                return new PciMutex(IntPtr.Zero);
            }
            return new PciMutex(h);
        }

        public bool Acquire(int timeoutMs)
        {
            if (_handle == IntPtr.Zero || _handle == INVALID_HANDLE)
            {
                return true; // no mutex available, proceed without it
            }
            uint r = WaitForSingleObject(_handle, (uint)timeoutMs);
            return r == 0u || r == 0x80u; // WAIT_OBJECT_0 or WAIT_ABANDONED
        }

        public void Release()
        {
            if (_handle != IntPtr.Zero && _handle != INVALID_HANDLE)
            {
                ReleaseMutex(_handle);
            }
        }

        public void Dispose()
        {
            if (_handle != IntPtr.Zero && _handle != INVALID_HANDLE)
            {
                CloseHandle(_handle);
                _handle = IntPtr.Zero;
            }
        }
    }

    // ------------------------------------------------------------------ Decoding

    private static byte[] LoadEmbeddedModule()
    {
        using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("AMDFamily17.bin"))
        {
            if (s == null)
            {
                throw new InvalidOperationException("embedded AMDFamily17.bin resource not found");
            }
            using (MemoryStream ms = new MemoryStream())
            {
                s.CopyTo(ms);
                return ms.ToArray();
            }
        }
    }

    private static double DecodeTctl(uint raw)
    {
        double t = ((raw >> 21) * 125) / 1000.0;
        bool offsetFlag = (raw & TEMP_RANGE_SEL) != 0 || (raw & TEMP_TJ_SEL) == TEMP_TJ_SEL;
        if (offsetFlag)
        {
            t -= 49.0;
        }
        return t;
    }

    private static bool IsAdmin()
    {
        try
        {
            WindowsIdentity id = WindowsIdentity.GetCurrent();
            WindowsPrincipal p = new WindowsPrincipal(id);
            return p.IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch
        {
            return false;
        }
    }

    private static string FormatTimestamp(DateTime now)
    {
        return now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);
    }

    private static void WriteAtomic(string path, string content)
    {
        string full = Path.GetFullPath(path);
        string tmp = full + ".tmp";
        File.WriteAllText(tmp, content, new UTF8Encoding(false));
        if (File.Exists(full))
        {
            try
            {
                File.Replace(tmp, full, null);
                return;
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
            File.Delete(full);
        }
        File.Move(tmp, full);
    }

    private static Mutex s_instanceMutex;

    private static void PrintUsage()
    {
        Console.WriteLine("Usage: cpu_temp_pawnio.exe [interval_ms] [count] [--out file] [--setup PawnIO_setup.exe]");
        Console.WriteLine("  interval_ms  sampling period in milliseconds, default 1000");
        Console.WriteLine("  count        number of samples, default 0 (run until Ctrl+C)");
        Console.WriteLine("  --out file   also write \"<unix_time> <temp_C>\" to this file after each sample");
        Console.WriteLine("  --setup exe  install PawnIO silently from this setup when the driver is missing");
    }

    private static string QuoteArgument(string a)
    {
        // Enough for the paths and numbers passed here: wrap in quotes and escape
        // embedded quotes/backslashes the way the Windows command line parser expects.
        var sb = new StringBuilder();
        sb.Append('"');
        int backslashes = 0;
        foreach (char c in a)
        {
            if (c == '\\')
            {
                backslashes++;
            }
            else if (c == '"')
            {
                sb.Append('\\', backslashes * 2 + 1);
                sb.Append('"');
                backslashes = 0;
            }
            else
            {
                sb.Append('\\', backslashes);
                sb.Append(c);
                backslashes = 0;
            }
        }
        sb.Append('\\', backslashes * 2);
        sb.Append('"');
        return sb.ToString();
    }

    private static bool TryRelaunchElevated(string[] args)
    {
        try
        {
            string exe = Assembly.GetExecutingAssembly().Location;
            var sb = new StringBuilder();
            foreach (string a in args)
            {
                if (a == "--elevated")
                {
                    continue;
                }
                if (sb.Length > 0)
                {
                    sb.Append(' ');
                }
                sb.Append(QuoteArgument(a));
            }
            if (sb.Length > 0)
            {
                sb.Append(' ');
            }
            sb.Append("--elevated");

            var psi = new ProcessStartInfo();
            psi.FileName = exe;
            psi.Arguments = sb.ToString();
            psi.Verb = "runas";
            psi.UseShellExecute = true;
            psi.WindowStyle = ProcessWindowStyle.Hidden;
            Process.Start(psi);
            return true;
        }
        catch (Exception ex)
        {
            Console.WriteLine("Elevation failed: " + ex.Message);
            return false;
        }
    }

    private static bool NeedsDriverInstall(IOException ex)
    {
        string m = ex.Message;
        return m.Contains("Win32 error 2)") || m.Contains("Win32 error 3)") || m.Contains("Win32 error 577)");
    }

    private static void InstallPawnIo(string setupPath)
    {
        Console.WriteLine("PawnIO driver not installed, running " + setupPath + " -install -silent");
        var psi = new ProcessStartInfo(setupPath, "-install -silent");
        psi.UseShellExecute = false;
        psi.CreateNoWindow = true;
        using (Process p = Process.Start(psi))
        {
            if (p == null)
            {
                throw new IOException("cannot start PawnIO setup");
            }
            p.WaitForExit();
            int code = p.ExitCode;
            if (code != 0 && code != 3010)
            {
                throw new IOException("PawnIO setup failed with exit code " + code);
            }
        }
        // The installer registers and starts the service; give it a moment before retrying.
        Thread.Sleep(1000);
    }

    private static PawnIoModule OpenWithOptionalInstall(string setupPath)
    {
        bool installAttempted = false;
        for (int attempt = 0; ; attempt++)
        {
            try
            {
                return PawnIoModule.OpenAndLoad(LoadEmbeddedModule());
            }
            catch (IOException ex)
            {
                if (!installAttempted && setupPath != null && File.Exists(setupPath) && NeedsDriverInstall(ex))
                {
                    installAttempted = true;
                    InstallPawnIo(setupPath);
                    continue;
                }
                if (installAttempted && attempt < 6 && NeedsDriverInstall(ex))
                {
                    Thread.Sleep(1000);
                    continue;
                }
                throw;
            }
        }
    }

    private static int Main(string[] args)
    {
        try
        {
            Console.OutputEncoding = new UTF8Encoding(false);
        }
        catch
        {
        }

        int intervalMs = 1000;
        int count = 0;
        string outPath = null;
        string setupPath = null;
        bool elevatedFlag = false;
        int positionals = 0;

        for (int i = 0; i < args.Length; i++)
        {
            string a = args[i];
            if (a == "--help" || a == "-h" || a == "/?")
            {
                PrintUsage();
                return 0;
            }
            if (a == "--elevated")
            {
                elevatedFlag = true;
                continue;
            }
            if (a == "--out")
            {
                if (i + 1 >= args.Length)
                {
                    Console.WriteLine("--out requires a file path");
                    return 64;
                }
                outPath = args[++i];
                continue;
            }
            if (a == "--setup")
            {
                if (i + 1 >= args.Length)
                {
                    Console.WriteLine("--setup requires a file path");
                    return 64;
                }
                setupPath = args[++i];
                continue;
            }
            int v;
            if (int.TryParse(a, NumberStyles.Integer, CultureInfo.InvariantCulture, out v))
            {
                if (positionals == 0)
                {
                    intervalMs = v;
                }
                else if (positionals == 1)
                {
                    count = v;
                }
                positionals++;
                continue;
            }
            Console.WriteLine("unknown argument: " + a);
            PrintUsage();
            return 64;
        }

        if (intervalMs < 100)
        {
            intervalMs = 100;
        }

        // PawnIO only allows administrators to open its device. When started by
        // nvtop (non-elevated), relaunch a hidden elevated copy through UAC.
        if (!IsAdmin() && !elevatedFlag)
        {
            if (!TryRelaunchElevated(args))
            {
                return 5;
            }
            return 0;
        }

        bool createdNew;
        s_instanceMutex = new Mutex(true, @"Local\nvtop_cpu_temp_helper", out createdNew);
        if (!createdNew)
        {
            // Another helper is already serving the temperature file.
            return 0;
        }

        Console.WriteLine("CPU temperature reader (PawnIO / AMD SMN) | " + FormatTimestamp(DateTime.Now));
        Console.WriteLine("Running as administrator: " + IsAdmin());

        PawnIoModule module = null;
        PciMutex pci = null;
        try
        {
            module = OpenWithOptionalInstall(setupPath);
            pci = PciMutex.Open();

            // Validate once before entering the loop so setup problems are reported clearly.
            double first = 0.0;
            uint rawFirst = 0;

            if (!pci.Acquire(50))
            {
                // Another tool holds the PCI mutex for long; keep going anyway.
            }
            try
            {
                rawFirst = module.ReadSmn(SMN_THM_TCON_CUR_TMP);
            }
            finally
            {
                pci.Release();
            }
            first = DecodeTctl(rawFirst);
            if (double.IsNaN(first) || first < -20.0 || first > 130.0)
            {
                throw new IOException("implausible CPU temperature " + first.ToString("F1", CultureInfo.InvariantCulture) +
                    " from raw SMN value 0x" + rawFirst.ToString("X8") + " at offset 0x" + SMN_THM_TCON_CUR_TMP.ToString("X8"));
            }
        }
        catch (Exception ex)
        {
            Console.WriteLine();
            Console.WriteLine("Failed to read CPU temperature: " + ex.Message);
            if (!IsAdmin())
            {
                Console.WriteLine("Hint: PawnIO device access requires administrator rights by default.");
                Console.WriteLine("      Right-click Command Prompt -> Run as administrator, then run this program again.");
            }
            if (module != null)
            {
                module.Dispose();
            }
            if (pci != null)
            {
                pci.Dispose();
            }
            return 2;
        }

        Console.WriteLine("Source: PawnIO AMDFamily17.bin (ioctl_read_smn 0x" + SMN_THM_TCON_CUR_TMP.ToString("X8") + ", Tctl/Tdie)");
        Console.WriteLine("Sampling every " + (intervalMs / 1000.0).ToString("0.###", CultureInfo.InvariantCulture) +
            " s, count=" + count + " (0 = until Ctrl+C).");
        Console.WriteLine();

        char degC = (char)0x2103;
        int i2 = 0;
        while (true)
        {
            DateTime now = DateTime.Now;
            try
            {
                if (!pci.Acquire(10))
                {
                    throw new IOException("PCI mutex busy");
                }
                uint raw;
                try
                {
                    raw = module.ReadSmn(SMN_THM_TCON_CUR_TMP);
                }
                finally
                {
                    pci.Release();
                }
                double t = DecodeTctl(raw);
                if (double.IsNaN(t) || t < -20.0 || t > 130.0)
                {
                    throw new IOException("implausible value 0x" + raw.ToString("X8"));
                }
                string valueText = t.ToString("F1", CultureInfo.InvariantCulture);
                Console.WriteLine("[" + FormatTimestamp(now) + "] CPU " + valueText + " " + degC);

                if (outPath != null)
                {
                    long unix = (long)(DateTime.UtcNow - new DateTime(1970, 1, 1, 0, 0, 0, DateTimeKind.Utc)).TotalSeconds;
                    WriteAtomic(outPath, unix.ToString(CultureInfo.InvariantCulture) + " " + valueText + "\n");
                }
            }
            catch (Exception ex)
            {
                Console.WriteLine("[" + FormatTimestamp(now) + "] read failed: " + ex.Message);
            }

            i2++;
            if (count > 0 && i2 >= count)
            {
                break;
            }
            Thread.Sleep(intervalMs);
        }

        module.Dispose();
        pci.Dispose();
        return 0;
    }
}
