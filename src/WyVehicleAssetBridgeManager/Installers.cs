using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Threading;
using Microsoft.Win32;

namespace WyVehicleAssetBridge.Setup
{
    internal sealed class InstallProgress
    {
        internal int StepIndex, StepCount;
        internal string Caption;
        internal int? Percent;
        internal long BytesCompleted;
        internal long? BytesTotal;
        internal string LogPath;
    }

    internal sealed class InstallResult
    {
        internal bool RestartRequired;
        internal string LogDirectory;
    }

    // Called on the UI's worker thread. Download/verification never elevates this app.
    // Only the selected vendor installer is elevated, after its signature is verified.
    internal static class Installers
    {
        internal enum VendorInstaller { Msi, WindowsSdk, VisualStudio }

        // Official sources / supported unattended installer arguments:
        // https://cmake.org/download/
        // https://aps.autodesk.com/developer/overview/3ds-max-api
        // https://learn.microsoft.com/en-us/windows/apps/windows-sdk/downloads
        // https://learn.microsoft.com/windows-server/administration/windows-commands/msiexec
        // https://learn.microsoft.com/en-us/visualstudio/install/command-line-parameter-examples
        private const string CMakeUrl = "https://github.com/Kitware/CMake/releases/download/v3.31.12/cmake-3.31.12-windows-x86_64.msi";
        private const string MaxSdkUrl = "https://autodesk-adn-transfer.s3.us-west-2.amazonaws.com/ADN+Extranet/M%26E/Max/Autodesk+3ds+Max+2025/SDK_3dsMax2025.msi";
        // Microsoft's archive entry: Windows SDK 10.0.22621.5040 (April 2025 servicing).
        // The installed headers/libraries retain the 10.0.22621.0 target directory.
        private const string WindowsSdkUrl = "https://go.microsoft.com/fwlink/?linkid=2311806";
        private const string SdkVersion = "10.0.22621.0";
        // Downloads and signature verification run independently. Only vendor
        // installers share a slot, because they can all invoke Windows Installer.
        private static readonly SemaphoreSlim InstallerSlot = new SemaphoreSlim(1, 1);
        private static readonly object ProcessPathLock = new object();

        private sealed class InstallContext
        {
            internal Action<InstallProgress> Progress;
            internal CancellationToken Cancellation;
            internal InstallResult Result;
            internal string InstallerLog;
            internal string Cache { get { return Result.LogDirectory; } }
            internal void Report(int step, string caption, int? percent)
            {
                ReportProgress(Progress, step, caption, percent, 0, null, InstallerLog ?? Cache);
            }
            internal void Prepare()
            {
                Cancellation.ThrowIfCancellationRequested();
                Report(2, "正在准备安装文件和日志目录", null);
                Directory.CreateDirectory(Cache);
                Report(2, "安装文件和日志目录已准备", 100);
            }
        }

        static Installers()
        {
            ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
        }

        internal static void Install(string key, Action<string> progress)
        {
            Install(key, delegate(InstallProgress value) {
                if (progress != null) progress(String.Format("[{0}/{1}] {2}{3}", value.StepIndex,
                    value.StepCount, value.Caption, value.Percent.HasValue ? " " + value.Percent.Value + "%" : ""));
            }, CancellationToken.None);
        }

        internal static InstallResult Install(string key, Action<InstallProgress> progress, CancellationToken cancellationToken)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (key != "CMake" && key != "MaxSdk" && key != "WindowsSdk" && key != "Toolchain")
                throw new ArgumentException("此项目不支持自动安装：" + key, "key");
            var context = new InstallContext {
                Progress = progress, Cancellation = cancellationToken,
                Result = new InstallResult { LogDirectory = Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "WyVehicleAssetBridge", "Installers", DateTime.UtcNow.ToString("yyyyMMdd-HHmmss") + "-" + Guid.NewGuid().ToString("N")) }
            };
            context.Report(1, "正在检查现有环境", null);
            if (!Environment.Is64BitOperatingSystem)
                throw new NotSupportedException("此项目需要 64 位 Windows。");
            switch (key)
            {
                case "CMake": InstallCMake(context); break;
                case "MaxSdk": InstallMaxSdk(context); break;
                case "WindowsSdk": InstallWindowsSdk(context); break;
                case "Toolchain": InstallToolchain(context); break;
            }
            if (context.Result.RestartRequired)
                context.Report(7, "安装已验证；请保存工作后自行重启 Windows", 100);
            return context.Result;
        }

        private static void InstallCMake(InstallContext context)
        {
            string installed = FindCMake();
            if (installed != null)
            {
                context.Report(7, "已验证 CMake 3.21+：" + installed, 100);
                return;
            }
            context.Prepare();
            string package = Download(CMakeUrl, Path.Combine(context.Cache, "cmake-3.31.12-windows-x86_64.msi"), "Kitware, Inc.", context);
            string log = Path.Combine(context.Cache, "cmake-install.log");
            RunElevated(MsiExecPath(), "/i " + Quote(package) +
                " ALLUSERS=1 ADD_CMAKE_TO_PATH=System /passive /norestart REBOOT=ReallySuppress /L*v " + Quote(log), log, context, VendorInstaller.Msi);
            context.Report(7, "正在验证 CMake 安装结果", null);
            RefreshProcessPath();
            installed = FindCMake();
            if (installed == null) throw new InvalidOperationException("CMake 安装器结束，但没有找到可运行的 CMake 3.21+。请查看：" + log);
            context.Report(7, "CMake 已验证：" + installed, 100);
        }

        private static void InstallMaxSdk(InstallContext context)
        {
            context.Prepare();
            string package = Download(MaxSdkUrl, Path.Combine(context.Cache, "SDK_3dsMax2025.msi"), "Autodesk, Inc.", context);
            string log = Path.Combine(context.Cache, "max2025-sdk-install.log");
            RunElevated(MsiExecPath(), "/i " + Quote(package) +
                " /passive /norestart REBOOT=ReallySuppress /L*v " + Quote(log), log, context, VendorInstaller.Msi);
            context.Report(7, "正在验证 3ds Max SDK 安装结果", null);
            // The package's own Directory table selects the supported default SDK location.
            // The UI re-scans the machine and writes the chosen SDK path to the project INI.
            string sdk = Path.Combine(ProgramFiles64(), "Autodesk", "3ds Max 2025 SDK", "maxsdk");
            if (Detection.Validate("MaxSdk", sdk).Length != 0)
            {
                // Existing installs can have a custom MSI target. Reuse the same
                // registry, uninstall-entry and environment discovery as the UI.
                var found = Detection.Scan(AppDomain.CurrentDomain.BaseDirectory, null);
                if (!found.TryGetValue("MaxSdk", out sdk) || Detection.Validate("MaxSdk", sdk).Length != 0)
                    throw new InvalidOperationException("3ds Max SDK 安装器已结束，但未验证到完整的 2025 SDK。若使用了自定义目录，请选择其 maxsdk 文件夹。日志：" + log);
            }
            context.Report(7, "3ds Max 2025 SDK 已验证：" + sdk, 100);
        }

        private static void InstallWindowsSdk(InstallContext context)
        {
            string root = FindWindowsSdkRoot();
            if (root != null)
            {
                context.Report(7, "Windows SDK " + SdkVersion + " 已验证：" + root, 100);
                return;
            }
            context.Prepare();
            string package = Download(WindowsSdkUrl, Path.Combine(context.Cache, "winsdksetup-22621.exe"), "Microsoft Corporation", context);
            FileVersionInfo version = FileVersionInfo.GetVersionInfo(package);
            if (version.FileMajorPart != 10 || version.FileBuildPart != 22621)
                throw new InvalidOperationException("官方 SDK 下载地址返回了意外版本：" + version.FileVersion + "。未执行安装。");
            string log = Path.Combine(context.Cache, "windows-sdk-install.log");
            // Real SDK installation registers KitsRoot10 and installs desktop headers,
            // x64/x86 libraries and tools. Merely unpacking an SDK would not do this.
            RunElevated(package, "/features OptionId.DesktopCPPx64 OptionId.DesktopCPPx86" +
                " /quiet /norestart /log " + Quote(log), log, context, VendorInstaller.WindowsSdk);
            context.Report(7, "正在验证 Windows SDK 安装结果", null);
            root = FindWindowsSdkRoot();
            if (root == null)
                throw new InvalidOperationException("Windows SDK 安装器结束，但未检测到完整的 " + SdkVersion +
                    " 头文件、x64 库和 rc.exe。请查看：" + log);
            context.Report(7, "Windows SDK " + SdkVersion + " 已安装并注册：" + root, 100);
        }

        private static void InstallToolchain(InstallContext context)
        {
            string vswhere = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
                "Microsoft Visual Studio", "Installer", "vswhere.exe");
            string instance = null;
            string product = null;
            if (File.Exists(vswhere))
            {
                VerifyPublisher(vswhere, "Microsoft Corporation");
                const string filter = "-latest -products * -version [17.0,18.0) ";
                instance = Capture(vswhere, filter + "-property installationPath").Trim();
                product = Capture(vswhere, filter + "-property productId").Trim();
            }
            string edition = "buildtools";
            if (!String.IsNullOrWhiteSpace(instance))
            {
                if (Detection.Validate("Toolchain", instance).Length == 0)
                {
                    context.Report(7, "VS 2022 v143 x64 工具链与 MSBuild 已验证：" + instance, 100);
                    return;
                }
                if (String.Equals(product, "Microsoft.VisualStudio.Product.Community", StringComparison.OrdinalIgnoreCase)) edition = "community";
                else if (String.Equals(product, "Microsoft.VisualStudio.Product.Professional", StringComparison.OrdinalIgnoreCase)) edition = "professional";
                else if (String.Equals(product, "Microsoft.VisualStudio.Product.Enterprise", StringComparison.OrdinalIgnoreCase)) edition = "enterprise";
                else if (!String.Equals(product, "Microsoft.VisualStudio.Product.BuildTools", StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException("发现不支持自动修改的 VS 2022 产品：" + product + "，路径：" + instance);
                context.Report(1, "将为现有 Visual Studio 2022 补齐 v143 C++ 工具", null);
            }
            else
            {
                instance = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
                    "Microsoft Visual Studio", "2022", "BuildTools");
                context.Report(1, "未找到 VS 2022，将安装 Visual Studio 2022 Build Tools", null);
            }
            context.Prepare();
            string bootstrapper = Download("https://aka.ms/vs/17/release/vs_" + edition + ".exe",
                Path.Combine(context.Cache, "vs_" + edition + ".exe"), "Microsoft Corporation", context);
            string workload = edition == "buildtools" ? "Microsoft.VisualStudio.Workload.VCTools" :
                "Microsoft.VisualStudio.Workload.NativeDesktop";
            string args = (!String.IsNullOrWhiteSpace(product) ? "modify " : "") + "--installPath " + Quote(instance) +
                " --add " + workload +
                " --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64" +
                " --add Microsoft.Component.MSBuild" +
                " --passive --norestart --wait";
            // --wait is a bootstrapper option (not supported by Installer/setup.exe).
            // It makes the exit code describe the finished install/modify operation.
            string vsLog = Path.Combine(Path.GetTempPath(), "dd_setup_*.log");
            RunElevated(bootstrapper, args, vsLog, context, VendorInstaller.VisualStudio);
            context.Report(7, "正在验证 VS 2022 v143 与 MSBuild", null);
            if (Detection.Validate("Toolchain", instance).Length != 0)
                throw new InvalidOperationException("VS 安装器结束，但目标实例缺少 v143 x64 编译器或 MSBuild：" + instance +
                    "。请查看 " + vsLog + " 并重新检测。");
            context.Report(7, "VS 2022 v143 x64 工具链与 MSBuild 已验证：" + instance, 100);
        }

        private static string Download(string url, string destination, string publisher, InstallContext context)
        {
            context.Cancellation.ThrowIfCancellationRequested();
            if (new Uri(url).Scheme != Uri.UriSchemeHttps)
                throw new InvalidOperationException("安装器必须从 HTTPS 官方地址下载。");
            context.Report(3, "正在连接官方下载地址", null);
            string partial = destination + ".partial";
            try
            {
                HttpWebRequest request = (HttpWebRequest)WebRequest.Create(url);
                request.AllowAutoRedirect = true;
                request.MaximumAutomaticRedirections = 8;
                request.Timeout = 60000;
                request.ReadWriteTimeout = 120000;
                request.UserAgent = "WyVehicleAssetBridge-EnvironmentSetup/0.2";
                // Abort also interrupts a blocked response/read when the user cancels.
                using (context.Cancellation.Register(request.Abort))
                using (HttpWebResponse response = (HttpWebResponse)request.GetResponse())
                {
                    if (response.ResponseUri.Scheme != Uri.UriSchemeHttps)
                        throw new InvalidOperationException("安装器下载被重定向到非 HTTPS 地址，已拒绝。");
                    using (Stream input = response.GetResponseStream())
                    using (FileStream output = new FileStream(partial, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                        CopyDownload(input, output, response.ContentLength, delegate(InstallProgress value) {
                            value.LogPath = context.Cache;
                            if (context.Progress != null) context.Progress(value);
                        }, context.Cancellation);
                }
                context.Cancellation.ThrowIfCancellationRequested();
                File.Move(partial, destination);
                context.Report(4, "正在验证安装包数字签名与发布者", null);
                VerifyPublisher(destination, publisher);
                context.Cancellation.ThrowIfCancellationRequested();
                context.Report(4, "数字签名已验证：" + publisher, 100);
                return destination;
            }
            catch (Exception error)
            {
                if (File.Exists(partial)) File.Delete(partial);
                if (context.Cancellation.IsCancellationRequested)
                    throw new OperationCanceledException("安装包下载或验证已取消。", error, context.Cancellation);
                throw;
            }
        }

        // Kept separate from HTTP so byte accounting, cancellation, incomplete
        // responses and simultaneous downloads can be exercised without a network.
        internal static long CopyDownload(Stream input, Stream output, long expectedLength,
            Action<InstallProgress> progress, CancellationToken cancellationToken)
        {
            cancellationToken.ThrowIfCancellationRequested();
            byte[] buffer = new byte[128 * 1024];
            long total = 0;
            long? length = expectedLength > 0 ? (long?)expectedLength : null;
            ReportProgress(progress, 3, "正在下载安装包", length.HasValue ? (int?)0 : null, total, length, null);
            Stopwatch elapsed = Stopwatch.StartNew();
            int read;
            while ((read = input.Read(buffer, 0, buffer.Length)) != 0)
            {
                cancellationToken.ThrowIfCancellationRequested();
                output.Write(buffer, 0, read);
                total += read;
                if (expectedLength >= 0 && total > expectedLength)
                    throw new IOException("安装器下载大小超过服务器声明，请重试。");
                if (elapsed.ElapsedMilliseconds >= 150)
                {
                    int? percent = length.HasValue ? (int?)(int)Math.Min(100, total * 100.0 / length.Value) : null;
                    ReportProgress(progress, 3, "正在下载安装包", percent, total, length, null);
                    elapsed.Restart();
                }
            }
            cancellationToken.ThrowIfCancellationRequested();
            if (total == 0 || (expectedLength >= 0 && total != expectedLength))
                throw new IOException("安装器下载不完整，请重试。");
            ReportProgress(progress, 3, "安装包下载完成", 100, total, length, null);
            return total;
        }

        private static void ReportProgress(Action<InstallProgress> progress, int step, string caption,
            int? percent, long bytesCompleted, long? bytesTotal, string log)
        {
            if (progress != null) progress(new InstallProgress {
                StepIndex = step, StepCount = 7, Caption = caption, Percent = percent,
                BytesCompleted = bytesCompleted, BytesTotal = bytesTotal, LogPath = log
            });
        }

        private static void RunElevated(string executable, string arguments, string log,
            InstallContext context, VendorInstaller vendor)
        {
            context.InstallerLog = log;
            ProcessStartInfo info = new ProcessStartInfo(executable, arguments);
            info.UseShellExecute = true;
            info.Verb = "runas";
            info.WorkingDirectory = context.Cache;
            // UAC/vendor progress may be displayed; do not elevate the parent UI.
            try
            {
                context.Result.RestartRequired = ExecuteInstaller(delegate {
                    ReportProgress(context.Progress, 6, "等待管理员授权并启动安装器", null, 0, null, log);
                    using (Process process = Process.Start(info))
                    {
                        if (process == null) throw new InvalidOperationException("无法启动安装器。");
                        string caption = vendor != VendorInstaller.Msi ? "正在安装；安装器可能继续下载组件，未提供百分比" :
                            "正在安装；安装器未提供百分比";
                        ReportProgress(context.Progress, 6, caption, null, 0, null, log);
                        Stopwatch elapsed = Stopwatch.StartNew();
                        // Cancellation after launch must not kill a vendor installer.
                        // It can leave machine-wide installation state inconsistent.
                        while (!process.WaitForExit(1000))
                            if (elapsed.ElapsedMilliseconds >= 5000)
                            {
                                ReportProgress(context.Progress, 6, caption, null, 0, null, log);
                                elapsed.Restart();
                            }
                        return process.ExitCode;
                    }
                }, context.Progress, context.Cancellation, log, 10000, 15 * 60 * 1000, vendor);
            }
            catch (Win32Exception error)
            {
                if (error.NativeErrorCode == 1223) throw new OperationCanceledException("管理员授权已取消，未执行安装。", error);
                throw;
            }
        }

        // The executor seam keeps queue/retry/cancellation tests isolated from
        // elevation and installation. In production it only invokes RunElevated's
        // verified vendor executable and returns that process's actual exit code.
        internal static bool ExecuteInstaller(Func<int> execute, Action<InstallProgress> progress,
            CancellationToken cancellationToken, string log, int retryDelayMilliseconds, int retryTimeoutMilliseconds,
            VendorInstaller vendor = VendorInstaller.Msi)
        {
            if (execute == null) throw new ArgumentNullException("execute");
            if (retryDelayMilliseconds < 1 || retryTimeoutMilliseconds < 1)
                throw new ArgumentOutOfRangeException("retryDelayMilliseconds");
            cancellationToken.ThrowIfCancellationRequested();
            ReportProgress(progress, 5, "正在等待系统安装器空闲", null, 0, null, log);
            InstallerSlot.Wait(cancellationToken);
            try
            {
                Stopwatch busyTime = null;
                while (true)
                {
                    cancellationToken.ThrowIfCancellationRequested();
                    ReportProgress(progress, 6, "正在启动系统安装器", null, 0, null, log);
                    int code = execute();
                    // Once launched, finish and validate even if cancellation was
                    // requested while the installer was running.
                    if (code == 0) return false;
                    if (code == 3010 || code == 1641) return true;
                    // Visual Studio's bootstrapper has its own cancellation and
                    // busy codes. Do not assign these meanings to MSI/SDK exits.
                    // https://learn.microsoft.com/visualstudio/install/use-command-line-parameters-to-install-visual-studio#error-codes
                    if (code == 1602 || code == 1223 || (vendor == VendorInstaller.VisualStudio && code == 5004))
                        throw new OperationCanceledException("安装已由用户取消。");
                    bool anotherInstall = code == 1618 || (vendor == VendorInstaller.VisualStudio && code == 1001);
                    if (!anotherInstall)
                        throw new InvalidOperationException("安装失败，退出码 " + code + "（0x" + code.ToString("X8") + "）。日志：" + log);
                    if (busyTime == null) busyTime = Stopwatch.StartNew();
                    int remaining = retryTimeoutMilliseconds - (int)Math.Min(Int32.MaxValue, busyTime.ElapsedMilliseconds);
                    if (remaining <= 0)
                        throw new InvalidOperationException("等待 Windows 中的其他安装任务超时，请稍后重试。日志：" + log);
                    ReportProgress(progress, 5, "其他程序正在安装，等待空闲后自动重试", null, 0, null, log);
                    if (cancellationToken.WaitHandle.WaitOne(Math.Min(retryDelayMilliseconds, remaining)))
                        cancellationToken.ThrowIfCancellationRequested();
                    if (busyTime.ElapsedMilliseconds >= retryTimeoutMilliseconds)
                        throw new InvalidOperationException("等待 Windows 中的其他安装任务超时，请稍后重试。日志：" + log);
                }
            }
            finally { InstallerSlot.Release(); }
        }

        private static string Quote(string value)
        {
            // CommandLineToArgvW-compatible quoting, including trailing backslashes.
            StringBuilder result = new StringBuilder("\"");
            int backslashes = 0;
            foreach (char c in value)
            {
                if (c == '\\') { backslashes++; continue; }
                if (c == '"') { result.Append('\\', backslashes * 2 + 1).Append(c); backslashes = 0; continue; }
                result.Append('\\', backslashes).Append(c);
                backslashes = 0;
            }
            return result.Append('\\', backslashes * 2).Append('"').ToString();
        }

        private static string Capture(string executable, string arguments)
        {
            ProcessStartInfo info = new ProcessStartInfo(executable, arguments);
            info.UseShellExecute = false;
            info.CreateNoWindow = true;
            info.RedirectStandardOutput = true;
            using (Process process = Process.Start(info))
            {
                string text = process.StandardOutput.ReadToEnd();
                process.WaitForExit();
                if (process.ExitCode != 0) throw new InvalidOperationException("检测命令失败：" + executable + "，退出码 " + process.ExitCode);
                return text;
            }
        }

        private static string ProgramFiles64()
        {
            return Environment.GetEnvironmentVariable("ProgramW6432") ?? Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
        }

        private static string MsiExecPath()
        {
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "msiexec.exe");
        }

        private static void RefreshProcessPath()
        {
            lock (ProcessPathLock)
            {
                string machine = Environment.GetEnvironmentVariable("PATH", EnvironmentVariableTarget.Machine) ?? "";
                string user = Environment.GetEnvironmentVariable("PATH", EnvironmentVariableTarget.User) ?? "";
                string current = Environment.GetEnvironmentVariable("PATH") ?? "";
                Environment.SetEnvironmentVariable("PATH", machine + ";" + user + ";" + current);
            }
        }

        private static string FindCMake()
        {
            string search = Path.Combine(ProgramFiles64(), "CMake", "bin") + ";" + (Environment.GetEnvironmentVariable("PATH") ?? "");
            foreach (string raw in search.Split(';'))
            {
                string directory = Environment.ExpandEnvironmentVariables(raw.Trim().Trim('"'));
                if (String.IsNullOrWhiteSpace(directory)) continue;
                try
                {
                    string file = Path.Combine(directory, "cmake.exe");
                    if (!File.Exists(file)) continue;
                    if (Detection.Validate("CMake", file).Length == 0) return file;
                }
                catch (Exception error) { if (!(error is IOException) && !(error is Win32Exception) && !(error is ArgumentException) && !(error is InvalidOperationException)) throw; }
            }
            return null;
        }

        private static string FindWindowsSdkRoot()
        {
            foreach (RegistryView view in new[] { RegistryView.Registry64, RegistryView.Registry32 })
                using (RegistryKey machine = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                using (RegistryKey key = machine.OpenSubKey(@"SOFTWARE\Microsoft\Windows Kits\Installed Roots"))
                {
                    string root = key == null ? null : key.GetValue("KitsRoot10") as string;
                    if (root != null && Detection.Validate("WindowsSdk", root).Length == 0) return root;
                }
            return null;
        }

        private static void VerifyPublisher(string path, string expectedPublisher)
        {
            WinTrustFile file = new WinTrustFile();
            file.Size = (uint)Marshal.SizeOf(typeof(WinTrustFile));
            file.Path = path;
            IntPtr filePointer = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(WinTrustFile)));
            Marshal.StructureToPtr(file, filePointer, false);
            WinTrustData data = new WinTrustData();
            data.Size = (uint)Marshal.SizeOf(typeof(WinTrustData));
            data.UIChoice = 2; // WTD_UI_NONE
            data.RevocationChecks = 1; // WTD_REVOKE_WHOLECHAIN
            data.UnionChoice = 1; // WTD_CHOICE_FILE
            data.File = filePointer;
            data.StateAction = 1; // WTD_STATEACTION_VERIFY; close state in finally.
            data.ProviderFlags = 0x80; // WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT
            Guid policy = new Guid("00AAC56B-CD44-11D0-8CC2-00C04FC295EE");
            try
            {
                int result = WinVerifyTrust(new IntPtr(-1), ref policy, ref data);
                if (result != 0)
                    throw new InvalidOperationException("安装器数字签名或证书链校验失败（0x" + result.ToString("X8") + "），未运行：" + path);
                using (X509Certificate2 certificate = new X509Certificate2(X509Certificate.CreateFromSignedFile(path)))
                {
                    string signer = certificate.GetNameInfo(X509NameType.SimpleName, false);
                    if (!String.Equals(signer, expectedPublisher, StringComparison.OrdinalIgnoreCase))
                        throw new InvalidOperationException("安装器发布者不符合预期。预期：" + expectedPublisher + "；实际：" + signer + "。未运行安装器。");
                }
            }
            finally
            {
                data.StateAction = 2; // WTD_STATEACTION_CLOSE
                WinVerifyTrust(new IntPtr(-1), ref policy, ref data);
                Marshal.DestroyStructure(filePointer, typeof(WinTrustFile));
                Marshal.FreeHGlobal(filePointer);
            }
        }

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct WinTrustFile
        {
            public uint Size;
            [MarshalAs(UnmanagedType.LPWStr)] public string Path;
            public IntPtr FileHandle;
            public IntPtr KnownSubject;
        }

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct WinTrustData
        {
            public uint Size;
            public IntPtr PolicyCallbackData;
            public IntPtr SIPClientData;
            public uint UIChoice;
            public uint RevocationChecks;
            public uint UnionChoice;
            public IntPtr File;
            public uint StateAction;
            public IntPtr StateData;
            public IntPtr URLReference;
            public uint ProviderFlags;
            public uint UIContext;
        }

        [DllImport("wintrust.dll", ExactSpelling = true, PreserveSig = true)]
        private static extern int WinVerifyTrust(IntPtr window, ref Guid action, ref WinTrustData data);
    }
}
