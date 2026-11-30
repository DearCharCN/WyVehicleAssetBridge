using System;
using System.Drawing;
using System.Windows.Forms;

namespace WyVehicleAssetBridge.Setup
{
    // Keep text-driven sizing in one place. Pixel constants below are design
    // units at 96 DPI; WinForms scales them once from each form's baseline.
    internal static class UiLayout
    {
        // Label.AutoEllipsis still measures wrapped text for an AutoSize table
        // row. A long path must never borrow height from the progress row.
        internal sealed class SingleLinePathLabel : Label
        {
            private const TextFormatFlags PathFlags = TextFormatFlags.SingleLine |
                TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix | TextFormatFlags.NoPadding;

            public override Size GetPreferredSize(Size proposedSize)
            {
                Size text = TextRenderer.MeasureText(Text ?? "", Font, Size.Empty,
                    TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix | TextFormatFlags.NoPadding);
                int width = text.Width + Padding.Horizontal;
                if (proposedSize.Width > 0) width = Math.Min(width, proposedSize.Width);
                return new Size(width, Font.Height + Padding.Vertical);
            }

            protected override void OnPaint(PaintEventArgs e)
            {
                Rectangle area = new Rectangle(Padding.Left, Padding.Top,
                    Math.Max(0, ClientSize.Width - Padding.Horizontal),
                    Math.Max(0, ClientSize.Height - Padding.Vertical));
                TextRenderer.DrawText(e.Graphics, Text ?? "", Font, area,
                    Enabled ? ForeColor : SystemColors.GrayText, PathFlags | TextFormatFlags.VerticalCenter);
            }
        }

        internal static TableLayoutPanel Stack()
        {
            var panel = new TableLayoutPanel {
                AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink,
                Dock = DockStyle.Top, ColumnCount = 1, RowCount = 0,
                Margin = Padding.Empty
            };
            panel.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            return panel;
        }

        internal static void Add(TableLayoutPanel panel, Control control)
        {
            int row = panel.RowCount++;
            panel.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            panel.Controls.Add(control, 0, row);
        }

        internal static void Wrap(Label label, Control widthSource)
        {
            label.AutoSize = true;
            label.AutoEllipsis = false;
            label.Dock = DockStyle.Fill;
            label.UseMnemonic = false;
            Action update = delegate {
                int width = Math.Max(1, widthSource.ClientSize.Width - widthSource.Padding.Horizontal - label.Margin.Horizontal);
                if (label.MaximumSize.Width != width) label.MaximumSize = new Size(width, 0);
            };
            widthSource.SizeChanged += delegate { update(); };
            label.ParentChanged += delegate { update(); };
            update();
        }

        internal static void FitToWorkingArea(Form form)
        {
            Rectangle area = Screen.FromControl(form).WorkingArea;
            int width = Math.Max(240, area.Width);
            int height = Math.Max(200, area.Height);
            // Fit the full work area on compact/high-DPI displays; extra margins
            // would consume the vertical space needed by the fixed page layout.
            form.MinimumSize = new Size(Math.Min(form.MinimumSize.Width, width), Math.Min(form.MinimumSize.Height, height));
            form.Size = new Size(Math.Min(form.Width, width), Math.Min(form.Height, height));
            if (!area.Contains(form.Bounds))
                form.Location = new Point(area.Left + (area.Width - form.Width) / 2, area.Top + (area.Height - form.Height) / 2);
        }
    }
}
