using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace WyVehicleAssetBridge.Setup
{
    internal sealed partial class SetupForm
    {
        private readonly Label ueDestination = new UiLayout.SingleLinePathLabel(), maxDestination = new UiLayout.SingleLinePathLabel(), publishStatus = new Label();
        private readonly Label ueVersion = new Label(), maxVersion = new Label();
        private readonly Label ueMismatch = new Label(), maxMismatch = new Label();
        private readonly TextBox publishLog = new TextBox();
        private readonly Button publishUE = new Button(), publishMax = new Button(), publishAll = new Button(), publishChanged = new Button();
        private bool publishing;
        private bool publishPageSelected, ueVersionMismatch, maxVersionMismatch;
        private readonly Timer publishVersionTimer = new Timer { Interval = 250 };
        private List<FileSystemWatcher> publishVersionWatchers = new List<FileSystemWatcher>();
        private readonly object publishVersionGate = new object();
        private bool publishVersionDisposed, publishVersionPending, publishVersionRefreshRunning;
        private long publishVersionRequest, publishVersionApplied;
        private DateTime publishVersionDueUtc;
        private DateTime publishWatcherRetryUtc;
        private string publishVersionWatchSignature = "";

        private void InstallNavigation(Control environmentPage)
        {
            var layout = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 1, Margin = Padding.Empty };
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 124));
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            var rail = new FlowLayoutPanel { Name = "MainNavigation", Dock = DockStyle.Fill,
                BackColor = Color.FromArgb(235, 240, 241), FlowDirection = FlowDirection.TopDown,
                Padding = new Padding(8, 14, 8, 8), Margin = Padding.Empty, WrapContents = false };
            var pages = new Panel { Name = "MainContent", Dock = DockStyle.Fill, Margin = Padding.Empty };
            Controls.Add(layout);
            layout.Controls.Add(rail, 0, 0);
            layout.Controls.Add(pages, 1, 0);
            var publishPage = CreatePublishPage();
            pages.Controls.Add(publishPage);
            pages.Controls.Add(environmentPage);
            var environment = Nav("EnvironmentNav", "环境配置");
            var publish = Nav("PublishNav", "发布插件");
            rail.Controls.Add(environment);
            rail.Controls.Add(publish);
            environment.CheckedChanged += delegate {
                if (environment.Checked) {
                    publishPageSelected = false;
                    publishPage.Visible = false;
                    environmentPage.Visible = true;
                }
            };
            publish.CheckedChanged += delegate {
                if (!publish.Checked) return;
                environmentPage.Visible = false;
                publishPage.Visible = true;
                publishPageSelected = true;
                ShowDestinations();
                UpdatePublishButtons();
            };
            publishVersionTimer.Tick += async delegate { await RefreshPublishVersionsIfReady(); };
            Activated += delegate { if (publishPageSelected) QueuePublishVersionRefresh(true); };
            publishVersionTimer.Start();
            environment.Checked = true;
        }

        private static RadioButton Nav(string name, string text)
        {
            var nav = new RadioButton { Name = name, Text = text, Appearance = Appearance.Button, AccessibleRole = AccessibleRole.PageTab,
                AutoSize = false, TextAlign = ContentAlignment.MiddleLeft, Size = new Size(108, 38), Padding = new Padding(9, 6, 6, 6),
                Margin = new Padding(0, 0, 0, 4), FlatStyle = FlatStyle.Flat,
                BackColor = Color.FromArgb(235, 240, 241), ForeColor = Ink, Cursor = Cursors.Hand };
            nav.FlatAppearance.BorderSize = 0;
            nav.FlatAppearance.CheckedBackColor = Color.White;
            nav.CheckedChanged += delegate { nav.ForeColor = nav.Checked ? Good : Ink; };
            return nav;
        }

        private Control CreatePublishPage()
        {
            var page = new TableLayoutPanel {
                Name = "PublishContent", Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 7,
                Padding = new Padding(12, 8, 12, 8), Margin = Padding.Empty
            };
            page.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 36));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 84));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 84));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 36));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 22));
            page.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            page.RowStyles.Add(new RowStyle(SizeType.Absolute, 38));
            page.Controls.Add(Title("发布插件", 15), 0, 0);
            page.Controls.Add(PublishRow("Unreal Engine 5", ueDestination, ueVersion, ueMismatch, publishUE, "UE"), 0, 1);
            page.Controls.Add(PublishRow("3ds Max 2025", maxDestination, maxVersion, maxMismatch, publishMax, "Max"), 0, 2);
            var actions = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false,
                Padding = new Padding(0, 4, 0, 0), Margin = Padding.Empty };
            StyleButton(publishAll, "全部发布", false);
            publishAll.Name = "PublishAll";
            publishAll.Margin = new Padding(0, 0, 10, 0);
            publishAll.Click += async delegate { await PublishAsync("Both"); };
            StyleButton(publishChanged, "增量发布", true);
            publishChanged.Name = "PublishChanged";
            publishChanged.Margin = Padding.Empty;
            publishChanged.Visible = false;
            publishChanged.Click += async delegate { await PublishAsync("Changed"); };
            actions.Controls.Add(publishAll);
            actions.Controls.Add(publishChanged);
            page.Controls.Add(actions, 0, 3);
            page.Controls.Add(Title("发布日志", 10), 0, 4);
            publishLog.Name = "PublishLog";
            publishLog.Dock = DockStyle.Fill;
            publishLog.Margin = Padding.Empty;
            publishLog.Multiline = true;
            publishLog.ReadOnly = true;
            publishLog.ScrollBars = ScrollBars.Both;
            publishLog.WordWrap = false;
            publishLog.BackColor = Color.FromArgb(246, 248, 249);
            publishLog.BorderStyle = BorderStyle.FixedSingle;
            page.Controls.Add(publishLog, 0, 5);
            publishStatus.Name = "PublishStatus";
            publishStatus.Dock = DockStyle.Fill;
            publishStatus.TextAlign = ContentAlignment.MiddleLeft;
            publishStatus.UseMnemonic = false;
            publishStatus.Margin = new Padding(0, 4, 0, 0);
            page.Controls.Add(publishStatus, 0, 6);
            var viewport = new Panel { Name = "PublishPage", Dock = DockStyle.Fill, Margin = Padding.Empty };
            viewport.Controls.Add(page);
            return viewport;
        }

        private Control PublishRow(string title, Label destination, Label version, Label mismatch, Button button, string target)
        {
            var row = new TableLayoutPanel {
                Dock = DockStyle.Fill, ColumnCount = 3, RowCount = 3,
                Padding = new Padding(8, 4, 8, 4), BackColor = Color.FromArgb(245, 247, 248),
                Margin = new Padding(0, 2, 0, 2)
            };
            row.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            row.RowStyles.Add(new RowStyle(SizeType.Percent, 40));
            row.RowStyles.Add(new RowStyle(SizeType.Percent, 30));
            row.RowStyles.Add(new RowStyle(SizeType.Percent, 30));
            row.Controls.Add(Title(title, 10), 0, 0);
            mismatch.Name = "PublishMismatch" + target;
            mismatch.ForeColor = Good;
            mismatch.AutoSize = true;
            mismatch.TextAlign = ContentAlignment.MiddleRight;
            mismatch.Dock = DockStyle.Fill;
            mismatch.Visible = false;
            mismatch.Margin = new Padding(8, 0, 8, 0);
            row.Controls.Add(mismatch, 1, 0);
            StyleButton(button, "发布 " + target + " 插件", false);
            button.Name = "Publish" + target;
            button.Anchor = AnchorStyles.Right;
            button.Click += async delegate { await PublishAsync(target); };
            row.Controls.Add(button, 2, 0);
            row.SetRowSpan(button, 3);
            destination.Name = "PublishDestination" + target;
            destination.ForeColor = Muted;
            destination.Text = "正在读取发布目录…";
            destination.Margin = Padding.Empty;
            destination.Dock = DockStyle.Fill;
            destination.AutoEllipsis = true;
            destination.UseMnemonic = false;
            destination.TextAlign = ContentAlignment.MiddleLeft;
            row.Controls.Add(destination, 0, 1);
            row.SetColumnSpan(destination, 2);
            version.Name = "PublishVersion" + target;
            version.ForeColor = Muted;
            version.Text = "已安装版本：正在读取…";
            version.Margin = Padding.Empty;
            version.Dock = DockStyle.Fill;
            version.UseMnemonic = false;
            version.TextAlign = ContentAlignment.MiddleLeft;
            version.Cursor = Cursors.Hand;
            version.Click += delegate { ShowDetail("已安装版本", tips.GetToolTip(version)); };
            row.Controls.Add(version, 0, 2);
            row.SetColumnSpan(version, 2);
            return row;
        }

        private void ShowDestinations()
        {
            // Resolving project junctions and hashing sources belongs to the worker,
            // not to the WinForms event handler.
            QueuePublishVersionRefresh(true);
            if (publishLog.TextLength == 0) publishStatus.Text = File.Exists(LocalConfig.FileName(root))
                ? "使用已保存的配置。发布会先编译插件，再安装到目标目录。"
                : "请先在「环境配置」创建本机 INI。";
        }

        private void UpdatePublishButtons()
        {
            bool enabled = !busy && !checking && activeInstallCount == 0 && File.Exists(LocalConfig.FileName(root));
            publishUE.Enabled = publishMax.Enabled = publishAll.Enabled = enabled;
            publishChanged.Enabled = enabled && (ueVersionMismatch || maxVersionMismatch);
            publishChanged.Visible = ueVersionMismatch || maxVersionMismatch;
            PublishButtonColor(publishUE, ueVersionMismatch);
            PublishButtonColor(publishMax, maxVersionMismatch);
            PublishButtonColor(publishAll, false);
            PublishButtonColor(publishChanged, true);
        }

        private static void PublishButtonColor(Button button, bool green)
        {
            button.BackColor = green ? Good : Color.White;
            button.ForeColor = green ? Color.White : Ink;
            button.FlatAppearance.BorderColor = green ? Good : Color.FromArgb(192, 202, 207);
        }

        private void QueuePublishVersionRefresh(bool immediate)
        {
            lock (publishVersionGate)
            {
                if (publishVersionDisposed) return;
                publishVersionRequest++;
                publishVersionPending = true;
                publishVersionDueUtc = DateTime.UtcNow.AddMilliseconds(immediate ? 0 : 600);
            }
        }

        private async Task RefreshPublishVersionsIfReady()
        {
            if (!publishPageSelected || busy || checking || activeInstallCount > 0 || publishing || publishVersionRefreshRunning) return;
            long request;
            lock (publishVersionGate)
            {
                if (publishVersionDisposed || !publishVersionPending || DateTime.UtcNow < publishVersionDueUtc) return;
                request = publishVersionRequest;
                publishVersionPending = false;
            }
            publishVersionRefreshRunning = true;
            try
            {
                var snapshot = await Task.Run(() => {
                    var result = new PublishVersionSnapshot {
                        UE = BuildPipeline.InspectVersion(root, "UE"), Max = BuildPipeline.InspectVersion(root, "Max")
                    };
                    result.Accepted = ReplacePublishVersionWatchers(request, result);
                    return result;
                });
                lock (publishVersionGate)
                {
                    if (publishVersionDisposed || !snapshot.Accepted || request != publishVersionRequest) return;
                }
                if (!publishPageSelected || busy || checking || activeInstallCount > 0 || publishing || snapshot.CoverageChanged)
                {
                    // New watcher coverage gets one confirmation read: a file may
                    // have changed between the first inspection and watcher setup.
                    QueuePublishVersionRefresh(true);
                    return;
                }
                RenderPublishVersion(snapshot.UE, ueDestination, ueVersion, ueMismatch, out ueVersionMismatch);
                RenderPublishVersion(snapshot.Max, maxDestination, maxVersion, maxMismatch, out maxVersionMismatch);
                lock (publishVersionGate) { publishVersionApplied = request; }
                UpdatePublishButtons();
            }
            catch (Exception error)
            {
                lock (publishVersionGate)
                {
                    if (publishVersionDisposed || request != publishVersionRequest) return;
                }
                var failed = new PluginVersionInfo { Failed = true, Description = "读取版本失败：" + error.Message };
                RenderPublishVersion(failed, ueDestination, ueVersion, ueMismatch, out ueVersionMismatch);
                RenderPublishVersion(failed, maxDestination, maxVersion, maxMismatch, out maxVersionMismatch);
                lock (publishVersionGate) { publishVersionApplied = request; }
                UpdatePublishButtons();
            }
            finally { publishVersionRefreshRunning = false; }
        }

        private void RenderPublishVersion(PluginVersionInfo info, Label destination, Label version, Label mismatch, out bool knownMismatch)
        {
            destination.Text = String.IsNullOrEmpty(info.Destination) ? "无法确定发布目录" : info.Destination;
            tips.SetToolTip(destination, String.IsNullOrEmpty(info.Destination) ? info.Description : info.Destination);
            bool installedKnown = !String.IsNullOrEmpty(info.Installed);
            bool comparisonFailed = installedKnown && info.Failed;
            string unknownVersion = info.Failed ? "读取失败（详情）" :
                String.IsNullOrWhiteSpace(info.Description) ? "版本未知" :
                info.Description.Length > 24 ? "版本未知（详情）" : info.Description;
            version.Text = "已安装版本：" + (installedKnown ? info.Installed.Substring(0, 12) : unknownVersion) +
                (comparisonFailed ? " · 源码比对失败（详情）" : "");
            version.ForeColor = info.Failed ? Attention : Muted;
            tips.SetToolTip(version, installedKnown ? info.Installed +
                (comparisonFailed ? "\r\n源码比对失败：" + info.Description : "") : info.Description);
            knownMismatch = info.Mismatch;
            mismatch.Text = knownMismatch ? "源码与插件版本不一致" : "";
            mismatch.Visible = knownMismatch;
            tips.SetToolTip(mismatch, knownMismatch ? "当前源码版本：" + info.Current : "");
        }

        // Watchers provide change signals; the timer never polls or hashes sources.
        // They are created on the worker as UNC paths and directory handles can block.
        private bool ReplacePublishVersionWatchers(long request, PublishVersionSnapshot snapshot)
        {
            var watches = new List<PublishWatchSpec>();
            AddPublishWatch(watches, Path.Combine(root, "ue_plugins", "WyVehicleAssetBridge"), true, "Source");
            AddPublishWatch(watches, Path.Combine(root, "3ds_plugins", "WyVehicleAssetBridge"), true, "Source");
            AddPublishWatch(watches, LocalConfig.FileName(root), false, "Config");
            AddPublishDestinationWatches(watches, snapshot.UE.Destination);
            AddPublishDestinationWatches(watches, snapshot.Max.Destination);
            var candidate = new List<FileSystemWatcher>();
            var signature = new StringBuilder();
            foreach (PublishWatchSpec spec in watches)
            {
                signature.Append(spec.Directory).Append('|').Append(spec.Scope).Append('|').Append(spec.Kind).Append('|')
                    .Append(spec.Recursive).AppendLine();
                FileSystemWatcher watcher = null;
                try
                {
                    watcher = new FileSystemWatcher(spec.Directory) { IncludeSubdirectories = spec.Recursive,
                        NotifyFilter = NotifyFilters.FileName | NotifyFilters.DirectoryName | NotifyFilters.LastWrite | NotifyFilters.Size,
                        InternalBufferSize = 16384 };
                    candidate.Add(watcher);
                    FileSystemEventHandler changed = delegate(object sender, FileSystemEventArgs args) {
                        if (PublishWatchMatches(spec, args.FullPath)) QueuePublishVersionRefresh(false);
                    };
                    watcher.Changed += changed;
                    watcher.Created += changed;
                    watcher.Deleted += changed;
                    watcher.Renamed += delegate(object sender, RenamedEventArgs args) {
                        if (PublishWatchMatches(spec, args.FullPath) || PublishWatchMatches(spec, args.OldFullPath))
                            QueuePublishVersionRefresh(false);
                    };
                    watcher.Error += delegate {
                        // Overflow can mean missed events. Coalesce recovery and
                        // back off if a share repeatedly refuses watcher handles.
                        lock (publishVersionGate)
                        {
                            if (publishVersionDisposed || DateTime.UtcNow < publishWatcherRetryUtc) return;
                            publishWatcherRetryUtc = DateTime.UtcNow.AddSeconds(30);
                        }
                        QueuePublishVersionRefresh(false);
                    };
                    watcher.EnableRaisingEvents = true;
                }
                catch (IOException) { if (watcher != null) { candidate.Remove(watcher); watcher.Dispose(); } }
                catch (UnauthorizedAccessException) { if (watcher != null) { candidate.Remove(watcher); watcher.Dispose(); } }
                catch (ArgumentException) { if (watcher != null) { candidate.Remove(watcher); watcher.Dispose(); } }
                catch (System.ComponentModel.Win32Exception) { if (watcher != null) { candidate.Remove(watcher); watcher.Dispose(); } }
            }
            List<FileSystemWatcher> old;
            bool accepted;
            lock (publishVersionGate)
            {
                accepted = !publishVersionDisposed && request == publishVersionRequest;
                if (accepted)
                {
                    old = publishVersionWatchers;
                    publishVersionWatchers = candidate;
                    snapshot.CoverageChanged = !String.Equals(publishVersionWatchSignature, signature.ToString(), StringComparison.OrdinalIgnoreCase);
                    publishVersionWatchSignature = signature.ToString();
                }
                else old = candidate;
            }
            foreach (FileSystemWatcher watcher in old) watcher.Dispose();
            return accepted;
        }

        private static void AddPublishDestinationWatches(List<PublishWatchSpec> watches, string destination)
        {
            if (String.IsNullOrWhiteSpace(destination)) return;
            AddPublishWatch(watches, destination, false, "Parent");
            if (Directory.Exists(destination)) AddPublishWatch(watches, destination, true, "Installed");
        }

        private static void AddPublishWatch(List<PublishWatchSpec> watches, string scope, bool recursive, string kind)
        {
            string full = Path.GetFullPath(scope).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string directory = kind == "Config" || kind == "Parent" ? Path.GetDirectoryName(full) : full;
            while (!String.IsNullOrEmpty(directory) && !Directory.Exists(directory)) directory = Path.GetDirectoryName(directory);
            if (String.IsNullOrEmpty(directory)) return;
            watches.Add(new PublishWatchSpec { Directory = directory, Scope = full, Recursive = recursive, Kind = kind });
        }

        private static bool PublishWatchMatches(PublishWatchSpec spec, string path)
        {
            if (spec.Kind == "Config") return String.Equals(path, spec.Scope, StringComparison.OrdinalIgnoreCase);
            string prefix = spec.Scope + Path.DirectorySeparatorChar;
            if (String.Equals(path, spec.Scope, StringComparison.OrdinalIgnoreCase) ||
                spec.Scope.StartsWith(path.TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase)) return true;
            // Scope is the plugin source tree, not its sibling build/SDK cache.
            // SourceFingerprint alone owns the generated-directory exclusion rules.
            return path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                List<FileSystemWatcher> old;
                lock (publishVersionGate)
                {
                    publishVersionDisposed = true;
                    publishVersionPending = false;
                    publishVersionRequest++;
                    old = publishVersionWatchers;
                    publishVersionWatchers = new List<FileSystemWatcher>();
                }
                publishVersionTimer.Stop();
                publishVersionTimer.Dispose();
                foreach (FileSystemWatcher watcher in old) watcher.Dispose();
                tips.Dispose();
            }
            base.Dispose(disposing);
        }

        private sealed class PublishWatchSpec
        {
            internal string Directory, Scope, Kind;
            internal bool Recursive;
        }

        private sealed class PublishVersionSnapshot
        {
            internal PluginVersionInfo UE, Max;
            internal bool Accepted, CoverageChanged;
        }

        private void AppendLog(ConcurrentQueue<string> pending)
        {
            string line;
            var chunk = new StringBuilder();
            while (pending.TryDequeue(out line)) chunk.AppendLine(line);
            if (chunk.Length == 0) return;
            const int limit = 80000;
            if (publishLog.TextLength + chunk.Length > limit)
            {
                var text = publishLog.Text + chunk;
                publishLog.Text = text.Substring(Math.Max(0, text.Length - limit));
            }
            else publishLog.AppendText(chunk.ToString());
            publishLog.SelectionStart = publishLog.TextLength;
            publishLog.ScrollToCaret();
        }

        private void PreparePublishApplications(List<BuildTarget> targets,
            Dictionary<string, EditorRestart> restarts, Action<string> report)
        {
            // Ask about Max first, so declining its publication need not close UE.
            foreach (var target in targets.OrderBy(t => t.Name == "Max" ? 0 : 1).ToArray())
            {
                if (RunningApplications.Find(target).Count == 0) continue;
                Func<bool> stillRunning = () => RunningApplications.Find(target).Count != 0;
                if (target.Name == "Max")
                {
                    if (!PublishCloseDialog.ConfirmMax(this, stillRunning))
                    {
                        targets.Remove(target);
                        report("已取消本次 Max 插件发布。");
                    }
                    continue;
                }
                while (true)
                {
                    bool reopen;
                    var choice = PublishCloseDialog.ConfirmUE(this, LocalConfig.ReopenUEAfterPublish(root),
                        value => LocalConfig.SaveReopenUEAfterPublish(root, value), stillRunning, out reopen);
                    if (choice == PublishCloseChoice.Cancel)
                    {
                        targets.Remove(target);
                        restarts.Remove(target.ProjectFile);
                        report("已取消本次 UE 插件发布。");
                        break;
                    }
                    if (choice == PublishCloseChoice.Manual)
                    {
                        // This is a per-publication override, never an INI change.
                        restarts.Remove(target.ProjectFile);
                        report("已确认 UE 手动关闭；本次发布后不会自动重新打开 UE。");
                        break;
                    }
                    var running = RunningApplications.Find(target);
                    if (running.Count == 0)
                    {
                        restarts.Remove(target.ProjectFile);
                        report("UE 已在自动保存前关闭；本次发布后不会自动重新打开 UE。");
                        break;
                    }
                    if (running.Count != 1 || !running[0].IdentityKnown || running[0].Headless)
                    {
                        string message = running.Count != 1
                            ? "检测到多个可能属于目标工程的 UE 进程。请分别保存并关闭，再点击“我已手动关闭”。"
                            : "无法安全自动操作该 UE 进程。请手动保存并关闭，再点击“我已手动关闭”。\r\n" + running[0].IdentityIssue;
                        MessageBox.Show(this, message, "无法自动关闭 UE", MessageBoxButtons.OK, MessageBoxIcon.Information);
                        continue;
                    }
                    var closed = EditorShutdown.Execute(this, running[0], report);
                    if (closed == EditorShutdownResult.Cancelled) continue;
                    if (closed == EditorShutdownResult.Closed && reopen)
                        restarts[target.ProjectFile] = new EditorRestart { Executable = running[0].Executable, ProjectFile = target.ProjectFile };
                    else restarts.Remove(target.ProjectFile);
                    break;
                }
            }
        }

        private async Task PublishAsync(string target)
        {
            if (busy || checking || activeInstallCount > 0) return;
            publishing = true;
            SetBusy(true);
            ShowDestinations();
            publishLog.Clear();
            publishStatus.ForeColor = Muted;
            string selection = target == "Both" ? "全部插件" : target == "Changed" ? "有版本差异的插件" : target + " 插件";
            publishStatus.Text = "正在编译并发布" + selection + "…";
            var lines = new ConcurrentQueue<string>();
            var restarts = new Dictionary<string, EditorRestart>(StringComparer.OrdinalIgnoreCase);
            using (var timer = new Timer { Interval = 120 })
            {
                timer.Tick += delegate { AppendLog(lines); };
                timer.Start();
                try
                {
                    var result = await Task.Run(() => new BuildPipeline(root, null, lines.Enqueue)
                        .Run(target == "Changed" ? "Both" : target, false, false, target == "Changed", targets =>
                            Invoke(new Action(() => PreparePublishApplications(targets, restarts, lines.Enqueue)))));
                    publishStatus.ForeColor = Good;
                    publishStatus.Text = result.Cancelled ? "已取消本次发布。" : result.Published.Count == 0
                        ? "没有需要增量发布的插件。" : String.Join("、", result.Published) + " 插件发布成功。";
                    if (result.Published.Contains("UE"))
                    {
                        foreach (var restart in restarts.Values)
                        {
                            try
                            {
                                lines.Enqueue("正在重新打开 UE 工程并恢复上次地图和资产窗口…");
                                await Task.Run(() => restart.Start());
                                lines.Enqueue("已启动 UE，正在加载工程。");
                            }
                            catch (Exception error)
                            {
                                lines.Enqueue("插件已发布，但 UE 重新打开失败：" + error.Message);
                                publishStatus.ForeColor = Attention;
                                publishStatus.Text = "插件发布成功，但 UE 重新打开失败，请查看日志。";
                            }
                        }
                    }
                }
                catch (Exception ex)
                {
                    lines.Enqueue(ex.Message);
                    publishStatus.ForeColor = Attention;
                    publishStatus.Text = "发布失败，请查看发布日志。";
                }
                finally
                {
                    timer.Stop();
                    AppendLog(lines);
                    tips.SetToolTip(publishStatus, publishStatus.Text);
                    publishing = false;
                    SetBusy(false);
                    QueuePublishVersionRefresh(true);
                }
            }
        }
    }
}
