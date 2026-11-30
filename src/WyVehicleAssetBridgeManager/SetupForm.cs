using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace WyVehicleAssetBridge.Setup
{
    internal sealed partial class SetupForm : Form
    {
        private sealed class Entry
        {
            internal Label Path, Status, ProgressText, InstallDetail;
            internal Button Action, Browse;
            internal ProgressBar Progress;
            internal bool Valid, Installing, Manual;
            internal string FullInstallDetail, Issue;
            internal long Generation;
        }

        private readonly string root;
        private readonly Dictionary<string, Entry> entries = new Dictionary<string, Entry>();
        private readonly Func<string, Action<InstallProgress>, CancellationToken, InstallResult> installOperation;
        private readonly SemaphoreSlim detectionGate = new SemaphoreSlim(1, 1);
        private Dictionary<string, string> paths;
        // Discoveries stay provisional until saved. A manual selection always wins.
        private Dictionary<string, string> configured;
        private readonly Label note = new Label();
        private readonly Button rescan = new Button(), save = new Button();
        private readonly ToolTip tips = new ToolTip();
        private bool busy, allValid, checking;
        private int activeInstallCount;
        private long configurationRevision;
        private static readonly Color Ink = Color.FromArgb(30, 44, 58);
        private static readonly Color Muted = Color.FromArgb(79, 96, 108);
        private static readonly Color Good = Color.FromArgb(29, 111, 82);
        private static readonly Color Attention = Color.FromArgb(150, 74, 22);

        internal SetupForm(string rootDirectory) : this(rootDirectory, Installers.Install) { }

        internal SetupForm(string rootDirectory,
            Func<string, Action<InstallProgress>, CancellationToken, InstallResult> installer)
        {
            if (installer == null) throw new ArgumentNullException("installer");
            SuspendLayout();
            root = rootDirectory;
            installOperation = installer;
            Text = "WyVehicleAssetBridgeManager · 载具资源桥接管理器";
            Font = new Font("Microsoft YaHei UI", 9F);
            ForeColor = Ink;
            BackColor = Color.White;
            StartPosition = FormStartPosition.CenterScreen;
            MinimumSize = new Size(916, 519);
            ClientSize = new Size(1040, 600);
            var body = new TableLayoutPanel {
                Name = "EnvironmentContent", Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 6,
                Padding = new Padding(12, 8, 12, 8), Margin = Padding.Empty, BackColor = BackColor
            };
            body.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 40));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 22));
            body.RowStyles.Add(new RowStyle(SizeType.Percent, 30));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 22));
            body.RowStyles.Add(new RowStyle(SizeType.Percent, 70));
            body.RowStyles.Add(new RowStyle(SizeType.Absolute, 42));
            var page = new Panel { Name = "EnvironmentPage", Dock = DockStyle.Fill, Margin = Padding.Empty };
            page.Controls.Add(body);
            InstallNavigation(page);
            var toolbar = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 3, RowCount = 1, Margin = Padding.Empty };
            toolbar.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            toolbar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            toolbar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            toolbar.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            toolbar.Controls.Add(Title("环境配置", 15), 0, 0);
            StyleButton(save, "保存配置", true);
            StyleButton(rescan, "重新检测", false);
            save.Name = "SaveConfig";
            rescan.Name = "Rescan";
            save.Anchor = rescan.Anchor = AnchorStyles.Right;
            toolbar.Controls.Add(rescan, 1, 0);
            toolbar.Controls.Add(save, 2, 0);
            body.Controls.Add(toolbar, 0, 0);
            body.Controls.Add(Title("应用与工程路径", 10), 0, 1);
            var applications = EntryGrid(3);
            body.Controls.Add(applications, 0, 2);
            AddEntry(applications, "Engine", "Unreal Engine 5", true, null);
            AddEntry(applications, "Project", "望月 UE 工程", true, null);
            AddEntry(applications, "Max", "3ds Max 2025", true, null);
            body.Controls.Add(Title("构建依赖", 10), 0, 3);
            var dependencies = EntryGrid(4);
            body.Controls.Add(dependencies, 0, 4);
            AddEntry(dependencies, "CMake", "CMake", false, "3.21+");
            AddEntry(dependencies, "MaxSdk", "3ds Max SDK", false, "2025");
            AddEntry(dependencies, "WindowsSdk", "Windows SDK", false, "10.0.22621.0");
            AddEntry(dependencies, "Toolchain", "MSVC v143", false, "Visual Studio 2022");
            note.Name = "EnvironmentNote";
            note.Dock = DockStyle.Fill;
            note.Margin = new Padding(0, 4, 0, 0);
            note.TextAlign = ContentAlignment.MiddleLeft;
            note.UseMnemonic = false;
            note.Click += delegate { ShowDetail(note.Text, tips.GetToolTip(note)); };
            body.Controls.Add(note, 0, 5);
            rescan.Click += async delegate { await RefreshPaths(null); };
            save.Click += async delegate { await SaveAsync(); };
            Shown += async delegate {
                FitManagerWindow();
                try { paths = LocalConfig.Read(root); }
                catch (Exception ex) { SetBusy(false); SetNote("读取 INI 失败，请修正后重新打开。" + ex.Message, true); return; }
                await RefreshPaths(null);
            };
            DpiChanged += delegate { if (!IsDisposed) BeginInvoke(new Action(FitManagerWindow)); };
            FormClosing += delegate(object sender, FormClosingEventArgs e) {
                if ((busy || checking || activeInstallCount > 0) && e.CloseReason == CloseReason.UserClosing)
                { e.Cancel = true; if (!publishing) SetNote("请等待当前检测或安装结束。", true); }
            };
            SetBusy(false);
            // Establish the design baseline only after every child exists.
            // Earlier layout passes would consume the DPI scale before the
            // navigation and dependency rows have been added to the form.
            AutoScaleDimensions = new SizeF(96F, 96F);
            AutoScaleMode = AutoScaleMode.Dpi;
            ResumeLayout(false);
            PerformLayout();
        }

        private void FitManagerWindow()
        {
            var area = Screen.FromControl(this).WorkingArea;
            double scale = DeviceDpi / 96.0;
            var target = SizeFromClientSize(new Size((int)Math.Ceiling(900 * scale), (int)Math.Ceiling(480 * scale)));
            MinimumSize = new Size(Math.Min(target.Width, area.Width), Math.Min(target.Height, area.Height));
            UiLayout.FitToWorkingArea(this);
        }

        private static TableLayoutPanel EntryGrid(int rows)
        {
            var grid = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = rows, Margin = Padding.Empty };
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            for (int index = 0; index < rows; ++index) grid.RowStyles.Add(new RowStyle(SizeType.Percent, 100F / rows));
            return grid;
        }

        private static Label Title(string text, float size)
        {
            return new Label { Text = text, Dock = DockStyle.Fill, TextAlign = ContentAlignment.MiddleLeft,
                AutoSize = false, UseMnemonic = false, Margin = Padding.Empty,
                Font = new Font("Microsoft YaHei UI", size, FontStyle.Bold), ForeColor = Ink };
        }

        private static void StyleButton(Button button, string caption, bool primary)
        {
            button.Text = caption;
            button.AutoSize = true;
            button.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            button.MinimumSize = new Size(86, 28);
            button.Padding = new Padding(7, 1, 7, 1);
            button.Margin = new Padding(3, 0, 0, 0);
            button.FlatStyle = FlatStyle.Flat;
            button.FlatAppearance.BorderColor = primary ? Good : Color.FromArgb(192, 202, 207);
            button.BackColor = primary ? Good : Color.White;
            button.ForeColor = primary ? Color.White : Ink;
            button.Cursor = Cursors.Hand;
        }

        private void AddEntry(TableLayoutPanel grid, string key, string label, bool manual, string version)
        {
            var row = new TableLayoutPanel {
                Name = key + "Card", Dock = DockStyle.Fill, ColumnCount = 4, RowCount = manual ? 1 : 2,
                Margin = new Padding(0, manual ? 1 : 2, 0, manual ? 1 : 2),
                Padding = new Padding(6, manual ? 1 : 2, 6, manual ? 1 : 2),
                BackColor = Color.FromArgb(245, 247, 248)
            };
            row.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 126));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            row.RowStyles.Add(new RowStyle(manual ? SizeType.Percent : SizeType.AutoSize, manual ? 100 : 0));
            if (!manual) row.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            var name = new Label {
                Name = key + "Name", Text = label, Dock = DockStyle.Fill, AutoSize = true, UseMnemonic = false,
                Font = new Font(Font, FontStyle.Bold), Margin = Padding.Empty, TextAlign = ContentAlignment.MiddleLeft
            };
            row.Controls.Add(name, 0, 0);
            if (!manual) row.Controls.Add(new Label {
                Name = key + "Version", Text = version, Dock = DockStyle.Fill, ForeColor = Muted,
                UseMnemonic = false, Margin = Padding.Empty, TextAlign = ContentAlignment.MiddleLeft
            }, 0, 1);
            var entry = new Entry { Manual = manual };
            entries.Add(key, entry);
            entry.Path = new UiLayout.SingleLinePathLabel {
                Name = key + "Path", Dock = DockStyle.Fill, AutoSize = true, AutoEllipsis = true,
                TextAlign = ContentAlignment.MiddleLeft, UseMnemonic = false, Margin = new Padding(0, 0, 6, 0)
            };
            row.Controls.Add(entry.Path, 1, 0);
            entry.Status = new Label {
                Name = key + "Status", Dock = DockStyle.Fill, AutoSize = manual, ForeColor = Muted,
                UseMnemonic = false, TextAlign = ContentAlignment.MiddleLeft, Margin = new Padding(0, 0, 6, 0), Cursor = Cursors.Hand
            };
            entry.Status.Click += delegate { ShowDetail(label, entry.Issue); };
            entry.Action = new Button { Name = key + "Action", Anchor = AnchorStyles.Right };
            StyleButton(entry.Action, manual ? "选择路径…" : "自动安装", false);
            entry.Action.AccessibleName = label + " " + entry.Action.Text;
            entry.Action.Click += async delegate {
                if (manual) { if (Pick(key)) await RefreshPaths(null); }
                else await InstallAsync(key, label);
            };
            row.Controls.Add(entry.Action, 3, 0);
            if (manual) row.Controls.Add(entry.Status, 2, 0);
            else
            {
                entry.Browse = new Button { Name = key + "Browse", Anchor = AnchorStyles.Right };
                StyleButton(entry.Browse, "选择路径…", false);
                entry.Browse.AccessibleName = label + " 选择路径";
                entry.Browse.Click += async delegate { if (Pick(key)) await RefreshPaths(null); };
                row.Controls.Add(entry.Browse, 2, 0);
            }
            entry.ProgressText = new Label {
                Name = key + "ProgressText", Dock = DockStyle.Fill, Margin = Padding.Empty,
                ForeColor = Ink, UseMnemonic = false, TextAlign = ContentAlignment.MiddleLeft, Visible = false
            };
            entry.Progress = new ProgressBar {
                Name = key + "Progress", Dock = DockStyle.Fill, Margin = new Padding(8, 5, 0, 5),
                Visible = false, MarqueeAnimationSpeed = 25
            };
            entry.InstallDetail = new Label {
                Name = key + "InstallDetail", Dock = DockStyle.Fill, Margin = new Padding(8, 0, 0, 0),
                ForeColor = Muted, UseMnemonic = false, TextAlign = ContentAlignment.MiddleLeft,
                Visible = false, Cursor = Cursors.Hand
            };
            entry.InstallDetail.Click += delegate { ShowDetail(label, entry.FullInstallDetail); };
            if (!manual)
            {
                // Progress and status share the reserved second row; starting
                // four installs never changes the page's total height.
                var footer = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 1, Margin = Padding.Empty };
                footer.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 58));
                footer.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 42));
                footer.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
                var textCell = new Panel { Dock = DockStyle.Fill, Margin = Padding.Empty };
                var progressCell = new Panel { Dock = DockStyle.Fill, Margin = Padding.Empty };
                textCell.Controls.Add(entry.Status);
                textCell.Controls.Add(entry.ProgressText);
                progressCell.Controls.Add(entry.Progress);
                progressCell.Controls.Add(entry.InstallDetail);
                footer.Controls.Add(textCell, 0, 0);
                footer.Controls.Add(progressCell, 1, 0);
                row.Controls.Add(footer, 1, 1);
                row.SetColumnSpan(footer, 3);
            }
            grid.Controls.Add(row, 0, grid.Controls.Count);
        }

        private void ShowDetail(string title, string detail)
        {
            if (!String.IsNullOrEmpty(detail)) MessageBox.Show(this, detail, title, MessageBoxButtons.OK, MessageBoxIcon.Information);
        }

        private static string DetailSummary(string detail)
        {
            if (String.IsNullOrEmpty(detail)) return "查看详情";
            string first = detail.Split(new[] { '。', '：', ':', '\r', '\n' }, 2)[0].Trim();
            return first.Length > 0 && first.Length <= 17 ? first + "（详情）" : "查看完整安装详情";
        }

        private static string ProgressCaption(InstallProgress value)
        {
            switch (value.StepIndex)
            {
                case 1: return "正在检查现有环境";
                case 2: return "正在准备安装文件";
                case 4: return value.Percent == 100 ? "安装包签名已验证" : "正在验证安装包签名";
                case 7: return value.Caption != null && value.Caption.Contains("重启") ? "已验证安装，需要重启" : "正在验证安装结果";
                case 6:
                    if (value.Caption != null && value.Caption.Contains("未提供百分比")) return "安装器处理中";
                    break;
            }
            return value.Caption;
        }

        private bool Pick(string key)
        {
            if (busy || checking || entries[key].Installing || paths == null) return false;
            string current = paths[key];
            if (key == "Project" || key == "CMake")
            {
                using (var dialog = new OpenFileDialog { Title = key == "Project" ? "选择望月的 UE 工程文件" : "选择 cmake.exe",
                    Filter = key == "Project" ? "Unreal 工程 (*.uproject)|*.uproject" : "CMake (cmake.exe)|cmake.exe",
                    CheckFileExists = true, RestoreDirectory = true })
                {
                    if (Directory.Exists(current)) dialog.InitialDirectory = current;
                    else if (File.Exists(current)) dialog.FileName = current;
                    if (dialog.ShowDialog(this) != DialogResult.OK) return false;
                    paths[key] = dialog.FileName;
                }
            }
            else
            {
                var descriptions = new Dictionary<string, string> {
                    { "Max", "选择含 3dsmax.exe 的安装目录" }, { "Engine", "选择含 Engine 文件夹的 UE5 安装目录" },
                    { "MaxSdk", "选择含 include 和 lib 的 maxsdk 目录" }, { "WindowsSdk", "选择 Windows Kits 的 10 目录" },
                    { "Toolchain", "选择含 VC 和 MSBuild 的 Visual Studio 2022 实例目录" }
                };
                using (var dialog = new FolderBrowserDialog { ShowNewFolderButton = false, Description = descriptions[key] })
                {
                    if (Directory.Exists(current)) dialog.SelectedPath = current;
                    if (dialog.ShowDialog(this) != DialogResult.OK) return false;
                    paths[key] = dialog.SelectedPath;
                }
            }
            if (configured == null) configured = new Dictionary<string, string>(paths);
            configured[key] = paths[key];
            configurationRevision++;
            entries[key].InstallDetail.Visible = false;
            entries[key].ProgressText.Visible = false;
            entries[key].Progress.Visible = false;
            entries[key].Status.Visible = true;
            return true;
        }

        private void SetNote(string message, bool error)
        {
            note.ForeColor = error ? Attention : Muted;
            note.Text = message.Length <= 100 ? message : DetailSummary(message);
            tips.SetToolTip(note, message);
        }

        private void SetBusy(bool value)
        {
            busy = value;
            UpdateEnvironmentButtons();
        }

        private void UpdateEnvironmentButtons()
        {
            UpdatePublishButtons();
            rescan.Enabled = !busy && !checking && paths != null;
            save.Enabled = !busy && !checking && activeInstallCount == 0 && allValid;
            foreach (var pair in entries)
            {
                bool manual = Array.IndexOf(LocalConfig.Applications, pair.Key) >= 0;
                Entry entry = pair.Value;
                // Rechecking one completed installation must not stop another
                // dependency from starting. Only path edits wait for the scan.
                entry.Action.Enabled = !busy && paths != null && !entry.Installing &&
                    (manual ? !checking : !entry.Valid);
                if (entry.Browse != null) entry.Browse.Enabled = !busy && !checking && paths != null && !entry.Installing;
            }
        }

        private void Render(string key, string issue, bool manual)
        {
            Entry entry = entries[key];
            string path = paths[key];
            bool ok = issue.Length == 0;
            // A later scan may observe external installation/removal. Replace
            // only this settled row's obsolete outcome; live progress belongs
            // to its current installer and must survive other rows' scans.
            if (!manual && !entry.Installing && entry.Valid != ok)
            {
                entry.ProgressText.Visible = false;
                entry.Progress.Visible = false;
                entry.InstallDetail.Visible = false;
                entry.Status.Visible = true;
                entry.FullInstallDetail = "";
                tips.SetToolTip(entry.ProgressText, "");
                tips.SetToolTip(entry.InstallDetail, "");
            }
            entry.Valid = ok;
            entry.Path.Text = path.Length > 0 ? path : (manual ? "请选择本机路径" : "未找到可用的安装");
            entry.Issue = issue;
            entry.Status.Text = ok ? "已验证" : String.IsNullOrEmpty(path) ? "未配置" : "路径待修正";
            entry.Status.ForeColor = ok ? Good : Attention;
            tips.SetToolTip(entry.Path, path);
            tips.SetToolTip(entry.Status, ok ? "已验证" : issue);
            if (!manual && !entry.Installing) entry.Action.Text = ok ? "已安装" : "自动安装";
        }

        private async Task RefreshPaths(string installMessage)
        {
            await detectionGate.WaitAsync();
            try
            {
                if (IsDisposed || paths == null) return;
                checking = true;
                UpdateEnvironmentButtons();
                if (activeInstallCount == 0) SetNote("正在检查路径并检测本机构建依赖…", false);
                if (configured == null) configured = new Dictionary<string, string>(paths);
                while (true)
                {
                    long revision = configurationRevision;
                    var input = new Dictionary<string, string>(configured, StringComparer.OrdinalIgnoreCase);
                    var check = await Task.Run(() => Detection.CheckEnvironment(root, input));
                    if (IsDisposed) return;
                    if (revision != configurationRevision) continue;
                    paths = check.Paths;
                    allValid = true;
                    foreach (string key in LocalConfig.Applications)
                    {
                        Render(key, check.Issues[key], true);
                        allValid &= check.Issues[key].Length == 0;
                    }
                    foreach (string key in LocalConfig.Dependencies)
                    {
                        Render(key, check.Issues[key], false);
                        allValid &= check.Issues[key].Length == 0;
                    }
                    break;
                }
                if (allValid && activeInstallCount == 0 && !File.Exists(LocalConfig.FileName(root)))
                {
                    // The detection gate serializes first-run saves, and path
                    // editing is disabled until this snapshot is committed.
                    var snapshot = new Dictionary<string, string>(paths);
                    await Task.Run(() => LocalConfig.Save(root, snapshot));
                    configured = snapshot;
                    SetNote("已创建本地配置   " + LocalConfig.FileName(root), false);
                }
                else if (activeInstallCount == 0)
                {
                    string hint = allValid ? "七项均已验证，可保存到 build_and_deploy.ini。" :
                        "七项全部通过后即可保存。首次配置会自动创建 build_and_deploy.ini。";
                    SetNote(String.IsNullOrEmpty(installMessage) ? hint : installMessage + "   " + hint, false);
                }
                else SetNote("正在处理 " + activeInstallCount + " 项安装，各项进度显示在对应依赖下方。", false);
            }
            catch (Exception ex) { allValid = false; if (!IsDisposed) SetNote("检测或写入失败。" + ex.Message, true); }
            finally
            {
                checking = false;
                if (!IsDisposed) UpdateEnvironmentButtons();
                detectionGate.Release();
            }
        }

        private async Task SaveAsync()
        {
            if (busy || checking || activeInstallCount > 0 || !allValid) return;
            SetBusy(true);
            try {
                var snapshot = new Dictionary<string, string>(paths);
                await Task.Run(() => LocalConfig.Save(root, snapshot));
                configured = snapshot;
                SetNote("已保存本地配置   " + LocalConfig.FileName(root), false);
            }
            catch (Exception ex) { SetNote("保存失败。" + ex.Message, true); }
            finally { SetBusy(false); }
        }

        private void RenderInstallProgress(string key, long generation, InstallProgress value)
        {
            if (IsDisposed || value == null) return;
            Entry entry = entries[key];
            if (!entry.Installing || generation != entry.Generation) return;
            int percent = value.Percent.HasValue ? Math.Max(0, Math.Min(100, value.Percent.Value)) : 0;
            string suffix = value.Percent.HasValue ? " " + percent + "%" : "";
            entry.ProgressText.ForeColor = Ink;
            entry.ProgressText.Text = "[" + value.StepIndex + "/" + value.StepCount + "] " + ProgressCaption(value) + suffix;
            entry.Status.Visible = false;
            entry.ProgressText.Visible = true;
            entry.Progress.Visible = true;
            entry.Progress.Style = value.Percent.HasValue ? ProgressBarStyle.Continuous : ProgressBarStyle.Marquee;
            entry.Progress.Value = percent;
            string detail = value.BytesCompleted > 0 ? "已下载 " + (value.BytesCompleted / 1048576.0).ToString("N1") + " MB" : "";
            if (value.BytesTotal.HasValue && value.BytesTotal.Value > 0)
                detail += " / " + (value.BytesTotal.Value / 1048576.0).ToString("N1") + " MB";
            entry.FullInstallDetail = detail;
            entry.InstallDetail.Visible = false;
            string full = value.Caption + suffix + (detail.Length > 0 ? "\n" + detail : "");
            if (!String.IsNullOrEmpty(value.LogPath)) full += "\n日志：" + value.LogPath;
            tips.SetToolTip(entry.ProgressText, full);
        }

        private async Task InstallAsync(string key, string label)
        {
            Entry entry = entries[key];
            if (busy || paths == null || entry.Installing || entry.Valid) return;
            entry.Installing = true;
            long generation = ++entry.Generation;
            activeInstallCount++;
            entry.Action.Text = "安装中…";
            entry.InstallDetail.Visible = false;
            RenderInstallProgress(key, generation, new InstallProgress { StepIndex = 1, StepCount = 7, Caption = "正在准备安装" });
            UpdateEnvironmentButtons();
            SetNote("正在处理 " + activeInstallCount + " 项安装，各项进度显示在对应依赖下方。", false);
            string failure = null;
            bool cancelled = false;
            InstallResult result = null;
            Action<InstallProgress> progress = value => {
                // Target the owning window explicitly. Progress<T> would depend
                // on whichever SynchronizationContext an embedding host installed.
                if (IsDisposed || !IsHandleCreated) return;
                try { BeginInvoke(new Action(() => RenderInstallProgress(key, generation, value))); }
                catch (InvalidOperationException) { if (!IsDisposed && IsHandleCreated) throw; }
            };
            try
            {
                result = await Task.Run(() => installOperation(key, progress, CancellationToken.None));
            }
            catch (OperationCanceledException ex) { failure = ex.Message; cancelled = true; }
            catch (Exception ex) { failure = ex.Message; }
            if (IsDisposed) return;
            // Keep the row reserved through its verification. Another finished
            // row may recheck at the same time, but scans and INI writes serialize.
            await RefreshPaths(null);
            if (IsDisposed) return;
            entry.Installing = false;
            activeInstallCount--;
            entry.Progress.Style = ProgressBarStyle.Continuous;
            entry.Progress.Value = failure == null && entry.Valid ? 100 : 0;
            entry.Progress.Visible = failure == null && entry.Valid;
            entry.ProgressText.Text = failure != null ? (cancelled ? "安装已取消" : "安装失败") :
                entry.Valid ? (result != null && result.RestartRequired ? "[7/7] 已安装，需要重启 100%" : "[7/7] 已验证安装结果 100%") : "安装已结束，请选择实际路径";
            entry.ProgressText.ForeColor = failure == null && entry.Valid ? Good : Attention;
            entry.FullInstallDetail = failure ?? (entry.Valid
                ? (result != null && result.RestartRequired ? "安装完成，需要重启 Windows 后生效。" : "安装完成。")
                : "请检查上方路径，或选择实际安装目录后重新检测。");
            if (result != null && !String.IsNullOrEmpty(result.LogDirectory))
                entry.FullInstallDetail += "  日志：" + result.LogDirectory;
            entry.InstallDetail.Text = DetailSummary(entry.FullInstallDetail);
            tips.SetToolTip(entry.InstallDetail, entry.FullInstallDetail);
            entry.InstallDetail.ForeColor = failure == null && entry.Valid ? Muted : Attention;
            entry.InstallDetail.Visible = failure != null || !entry.Valid;
            tips.SetToolTip(entry.ProgressText, entry.FullInstallDetail);
            entry.Action.Text = entry.Valid ? "已安装" : failure == null ? "自动安装" : "重试安装";
            UpdateEnvironmentButtons();
            // The last completed task may now commit the initial configuration.
            if (activeInstallCount == 0) await RefreshPaths(null);
        }
    }
}
