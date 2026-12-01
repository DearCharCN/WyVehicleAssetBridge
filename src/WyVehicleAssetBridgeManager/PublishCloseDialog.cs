using System;
using System.Drawing;
using System.Windows.Forms;

namespace WyVehicleAssetBridge.Setup
{
    internal sealed class PublishCloseDialog : Form
    {
        private static readonly Color Ink = Color.FromArgb(30, 44, 58);
        private static readonly Color Muted = Color.FromArgb(79, 96, 108);
        private static readonly Color Good = Color.FromArgb(29, 111, 82);
        private static readonly Color Attention = Color.FromArgb(150, 74, 22);
        private readonly Label status;
        private readonly Button proceed;

        private PublishCloseDialog(bool forMax)
        {
            SuspendLayout();
            Name = forMax ? "MaxPublishCloseDialog" : "UEPublishCloseDialog";
            Text = "发布插件";
            Font = new Font("Microsoft YaHei UI", 9F);
            ForeColor = Ink;
            BackColor = Color.White;
            ClientSize = new Size(560, 240);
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
                    : "请先在 UE 中保存未保存的资源和地图并关闭 UE，然后点击“我已手动关闭”。"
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
            proceed = CreateButton(forMax ? "我已关闭" : "我已手动关闭", true);
            proceed.Name = forMax ? "ConfirmPublishClose" : "ConfirmManualUEClose";
            actions.Controls.Add(proceed);
            var cancel = CreateButton("不发布", false);
            cancel.Name = "CancelPublishClose";
            cancel.DialogResult = DialogResult.Cancel;
            actions.Controls.Add(cancel);
            UiLayout.Add(body, actions);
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
            using (var dialog = new PublishCloseDialog(true))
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

        internal static bool ConfirmUE(IWin32Window owner, Func<bool> isStillRunning)
        {
            if (isStillRunning == null) throw new ArgumentNullException("isStillRunning");
            using (var dialog = new PublishCloseDialog(false))
            {
                dialog.proceed.Click += delegate {
                    try
                    {
                        if (isStillRunning())
                        {
                            dialog.ShowStatus("仍检测到当前工程的 UE 进程，请关闭后再点击“我已手动关闭”。");
                            return;
                        }
                        dialog.DialogResult = DialogResult.OK;
                    }
                    catch (Exception ex)
                    {
                        dialog.ShowStatus("检查 UE 进程失败：" + ex.Message);
                    }
                };
                return dialog.ShowDialog(owner) == DialogResult.OK;
            }
        }
    }
}
