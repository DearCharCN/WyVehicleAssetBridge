using System;
using System.Drawing;
using System.Windows.Forms;

namespace WyVehicleAssetBridge.Setup
{
    internal enum PublishCloseChoice { Cancel, Automatic, Manual }

    internal sealed class PublishCloseDialog : Form
    {
        private static readonly Color Ink = Color.FromArgb(30, 44, 58);
        private static readonly Color Muted = Color.FromArgb(79, 96, 108);
        private static readonly Color Good = Color.FromArgb(29, 111, 82);
        private static readonly Color Attention = Color.FromArgb(150, 74, 22);
        private readonly Label status;
        private readonly Button proceed;
        private readonly Button manual;
        private readonly CheckBox reopen;

        private PublishCloseDialog(bool forMax, bool reopenInitially)
        {
            SuspendLayout();
            Name = forMax ? "MaxPublishCloseDialog" : "UEPublishCloseDialog";
            Text = "发布插件";
            Font = new Font("Microsoft YaHei UI", 9F);
            ForeColor = Ink;
            BackColor = Color.White;
            ClientSize = new Size(560, 300);
            MinimumSize = new Size(320, 220);
            FormBorderStyle = FormBorderStyle.FixedDialog;
            StartPosition = FormStartPosition.CenterParent;
            ShowInTaskbar = false;
            MinimizeBox = false;
            MaximizeBox = false;

            var body = UiLayout.Stack();
            body.Padding = new Padding(20);
            Controls.Add(body);

            var title = new Label {
                Name = "PublishCloseTitle", AutoSize = true, Dock = DockStyle.Fill,
                Text = forMax ? "发布Max插件需要先关闭Max进程" : "发布UE插件需要先关闭UE进程",
                Font = new Font(Font.FontFamily, 12F, FontStyle.Bold),
                Margin = new Padding(0, 0, 0, 12)
            };
            UiLayout.Wrap(title, body);
            UiLayout.Add(body, title);
            var explanation = new Label {
                AutoSize = true, Dock = DockStyle.Fill, ForeColor = Muted,
                Margin = new Padding(0, 0, 0, 16),
                Text = forMax
                    ? "请先在 3ds Max 中保存当前文件并关闭 3ds Max，然后点击“我已关闭”。"
                    : "保存未保存的资源后关闭 UE，关闭完成后继续发布插件。也可手动保存并关闭 UE，再点击“我已手动关闭”；本次不会自动重开。"
            };
            UiLayout.Wrap(explanation, body);
            UiLayout.Add(body, explanation);
            status = new Label {
                Name = "PublishCloseStatus", AutoSize = true, Dock = DockStyle.Fill,
                ForeColor = Attention,
                Margin = new Padding(0, 0, 0, 16), Visible = false
            };
            UiLayout.Wrap(status, body);
            UiLayout.Add(body, status);

            var actions = new FlowLayoutPanel {
                AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Dock = DockStyle.Fill,
                WrapContents = true, Margin = Padding.Empty
            };
            proceed = CreateButton(forMax ? "我已关闭" : "保存文件并关闭", true);
            proceed.Name = "ConfirmPublishClose";
            actions.Controls.Add(proceed);
            if (!forMax)
            {
                manual = CreateButton("我已手动关闭", false);
                manual.Name = "ConfirmManualUEClose";
                manual.Anchor = AnchorStyles.None;
                manual.Margin = new Padding(10, 0, 10, 0);
                actions.Controls.Add(manual);
            }
            var cancel = CreateButton(forMax ? "不发布" : "否", false);
            cancel.Name = "CancelPublishClose";
            cancel.DialogResult = DialogResult.Cancel;
            actions.Controls.Add(cancel);
            UiLayout.Add(body, actions);
            if (!forMax)
            {
                reopen = new CheckBox {
                    Name = "ReopenUEAfterPublish", Text = "发布完成后打开UE", AutoSize = true,
                    Checked = reopenInitially, Margin = new Padding(0, 10, 0, 0)
                };
                UiLayout.Add(body, reopen);
            }
            Shown += delegate {
                ClientSize = new Size(ClientSize.Width, Math.Max(ClientSize.Height, body.PreferredSize.Height));
                UiLayout.FitToWorkingArea(this);
            };
            status.VisibleChanged += delegate {
                if (!Visible) return;
                ClientSize = new Size(ClientSize.Width, Math.Max(ClientSize.Height, body.PreferredSize.Height));
                UiLayout.FitToWorkingArea(this);
            };
            AcceptButton = proceed;
            CancelButton = cancel;
            AutoScaleDimensions = new SizeF(96F, 96F);
            AutoScaleMode = AutoScaleMode.Dpi;
            ResumeLayout(false);
            PerformLayout();
        }

        private static Button CreateButton(string caption, bool primary)
        {
            var button = new Button {
                Text = caption, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink,
                MinimumSize = new Size(primary ? 140 : 88, 36), Padding = new Padding(12, 4, 12, 4),
                Margin = new Padding(0, 0, 8, 6), FlatStyle = FlatStyle.Flat, Cursor = Cursors.Hand,
                BackColor = primary ? Good : Color.White, ForeColor = primary ? Color.White : Ink
            };
            button.FlatAppearance.BorderColor = primary ? Good : Color.FromArgb(192, 202, 207);
            return button;
        }

        private void ShowStatus(string message)
        {
            status.Text = message;
            status.Visible = true;
        }

        internal static bool ConfirmMax(IWin32Window owner, Func<bool> isStillRunning)
        {
            if (isStillRunning == null) throw new ArgumentNullException("isStillRunning");
            using (var dialog = new PublishCloseDialog(true, false))
            {
                dialog.proceed.Click += delegate {
                    try
                    {
                        if (isStillRunning())
                        {
                            dialog.ShowStatus("仍检测到 3ds Max 进程，请关闭后再点击“我已关闭”。");
                            return;
                        }
                        dialog.DialogResult = DialogResult.OK;
                    }
                    catch (Exception ex)
                    {
                        dialog.ShowStatus("检查 3ds Max 进程失败：" + ex.Message);
                    }
                };
                return dialog.ShowDialog(owner) == DialogResult.OK;
            }
        }

        internal static PublishCloseChoice ConfirmUE(IWin32Window owner, bool reopenInitially,
            Action<bool> savePreference, Func<bool> isStillRunning, out bool reopenAfterPublish)
        {
            if (savePreference == null) throw new ArgumentNullException("savePreference");
            if (isStillRunning == null) throw new ArgumentNullException("isStillRunning");
            using (var dialog = new PublishCloseDialog(false, reopenInitially))
            {
                PublishCloseChoice choice = PublishCloseChoice.Cancel;
                dialog.reopen.CheckedChanged += delegate {
                    try
                    {
                        savePreference(dialog.reopen.Checked);
                        dialog.status.Visible = false;
                        dialog.proceed.Enabled = true;
                    }
                    catch (Exception ex)
                    {
                        dialog.ShowStatus("保存重开设置失败，请重新勾选后重试：" + ex.Message);
                        dialog.proceed.Enabled = false;
                    }
                };
                dialog.proceed.Click += delegate {
                    choice = PublishCloseChoice.Automatic;
                    dialog.DialogResult = DialogResult.OK;
                };
                dialog.manual.Click += delegate {
                    try
                    {
                        if (isStillRunning())
                        {
                            dialog.ShowStatus("仍检测到当前工程的 UE 进程，请关闭后再点击“我已手动关闭”。");
                            return;
                        }
                        choice = PublishCloseChoice.Manual;
                        dialog.DialogResult = DialogResult.OK;
                    }
                    catch (Exception ex)
                    {
                        dialog.ShowStatus("检查 UE 进程失败：" + ex.Message);
                    }
                };
                bool confirmed = dialog.ShowDialog(owner) == DialogResult.OK;
                reopenAfterPublish = confirmed && choice == PublishCloseChoice.Automatic && dialog.reopen.Checked;
                return confirmed ? choice : PublishCloseChoice.Cancel;
            }
        }
    }
}
