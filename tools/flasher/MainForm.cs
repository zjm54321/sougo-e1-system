using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace E1Flasher
{
    public enum DdrSourceKind
    {
        StockExtractedV129 = 0,
        ExternalDownloaded = 1
    }

    public enum FlashInputKind
    {
        PlanJson = 0,
        SingleImageOrKloader = 1
    }

    public class DeviceInfo
    {
        public bool Connected;
        public string Mode;
        public string HardwareId;
        public string DevicePath;
        public string SplStatus;
        public string SplSha256;
    }

    public class BackupOptions
    {
        public string OutputDir;
        public bool IncludeUserdata;
        public bool IncludeSdcard;
        public DdrSourceKind DdrSource;
        public string CustomDdrPath;
        public string UsbPlugPath;
    }

    public class FlashOptions
    {
        public FlashInputKind InputKind;
        public string PlanOrImagePath;
        public ulong SingleTargetLba;
        public bool ProtectIdb;
        public bool SkipIdbIfSplMatches;
        public DdrSourceKind DdrSource;
        public string CustomDdrPath;
        public string UsbPlugPath;
    }

    public interface IFlasherHost
    {
        DeviceInfo DetectDevice();
        void StartBackup(BackupOptions opt, Action<int, string, double> onProgress, Action<string> onLog, Action<bool, string> onDone);
        void StartFlash(FlashOptions opt, Action<int, string, double> onProgress, Action<string> onLog, Action<bool, string> onDone);
        string ResolveDefaultAdbPath();
        void RunAdbCommand(string adbPath, string args, Action<string> onOutput, Action<int> onExit);
        void OpenAdbShellWindow(string adbPath);
        void OpenUrl(string url);
    }

    public class MainForm : Form
    {
        private static class Palette
        {
            public static readonly Color Surface = Color.FromArgb(247, 248, 250);
            public static readonly Color Card = Color.White;
            public static readonly Color CardBorder = Color.FromArgb(220, 225, 233);
            public static readonly Color HeaderBg = Color.White;
            public static readonly Color SubtleBg = Color.FromArgb(241, 244, 249);
            public static readonly Color Primary = Color.FromArgb(26, 115, 232);
            public static readonly Color PrimaryHover = Color.FromArgb(21, 87, 176);
            public static readonly Color PrimaryPressed = Color.FromArgb(18, 72, 148);
            public static readonly Color Danger = Color.FromArgb(197, 34, 31);
            public static readonly Color DangerHover = Color.FromArgb(165, 25, 22);
            public static readonly Color DangerSurface = Color.FromArgb(252, 232, 230);
            public static readonly Color DangerBorder = Color.FromArgb(234, 134, 128);
            public static readonly Color SafeAccent = Color.FromArgb(19, 115, 51);
            public static readonly Color SafeSurface = Color.FromArgb(230, 244, 234);
            public static readonly Color SafeBorder = Color.FromArgb(168, 218, 181);
            public static readonly Color WarnText = Color.FromArgb(176, 96, 0);
            public static readonly Color WarnSurface = Color.FromArgb(254, 247, 224);
            public static readonly Color WarnBorder = Color.FromArgb(245, 208, 138);
            public static readonly Color TextPrimary = Color.FromArgb(31, 35, 41);
            public static readonly Color TextSecondary = Color.FromArgb(95, 107, 122);
            public static readonly Color SecondaryBtnHover = Color.FromArgb(240, 243, 248);
            public static readonly Color SecondaryBtnBorder = Color.FromArgb(203, 210, 220);
            public static readonly Color DisabledBg = Color.FromArgb(232, 236, 241);
            public static readonly Color DisabledFg = Color.FromArgb(140, 149, 163);
            public static readonly Color TerminalBg = Color.FromArgb(22, 27, 34);
            public static readonly Color TerminalFg = Color.FromArgb(230, 237, 243);
            public static readonly Color LogBg = Color.FromArgb(250, 251, 252);
        }

        private enum ButtonKind
        {
            Primary = 0,
            Secondary = 1,
            Danger = 2
        }

        private sealed class CardPanel : Panel
        {
            private Color _cardBorderColor = Palette.CardBorder;
            private Color _accentStripeColor = Color.Transparent;

            public CardPanel()
            {
                DoubleBuffered = true;
                BackColor = Palette.Card;
                ResizeRedraw = true;
            }

            public Color CardBorderColor
            {
                get { return _cardBorderColor; }
                set
                {
                    _cardBorderColor = value;
                    Invalidate();
                }
            }

            public Color AccentStripeColor
            {
                get { return _accentStripeColor; }
                set
                {
                    _accentStripeColor = value;
                    Invalidate();
                }
            }

            protected override void OnPaint(PaintEventArgs e)
            {
                base.OnPaint(e);
                Rectangle rect = ClientRectangle;
                if (rect.Width <= 1 || rect.Height <= 1)
                {
                    return;
                }

                if (_accentStripeColor != Color.Transparent)
                {
                    float scale = e.Graphics.DpiX / 96.0f;
                    int stripeWidth = Math.Max(4, (int)Math.Round(4.0f * scale));
                    using (SolidBrush stripeBrush = new SolidBrush(_accentStripeColor))
                    {
                        e.Graphics.FillRectangle(stripeBrush, 0, 0, stripeWidth, rect.Height);
                    }
                }

                using (Pen pen = new Pen(_cardBorderColor, 1.0f))
                {
                    e.Graphics.DrawRectangle(pen, 0, 0, rect.Width - 1, rect.Height - 1);
                }
            }
        }

        private sealed class ModernButton : Button
        {
            private ButtonKind _kind = ButtonKind.Secondary;

            public ModernButton()
            {
                FlatStyle = FlatStyle.Flat;
                UseVisualStyleBackColor = false;
                Cursor = Cursors.Hand;
                AutoSize = true;
                AutoSizeMode = AutoSizeMode.GrowAndShrink;
                TextAlign = ContentAlignment.MiddleCenter;
                ApplyStyle();
            }

            public ButtonKind Kind
            {
                get { return _kind; }
                set
                {
                    _kind = value;
                    ApplyStyle();
                }
            }

            protected override void OnEnabledChanged(EventArgs e)
            {
                base.OnEnabledChanged(e);
                ApplyStyle();
            }

            private void ApplyStyle()
            {
                if (!Enabled)
                {
                    BackColor = Palette.DisabledBg;
                    ForeColor = Palette.DisabledFg;
                    FlatAppearance.BorderSize = 1;
                    FlatAppearance.BorderColor = Palette.CardBorder;
                    FlatAppearance.MouseOverBackColor = Palette.DisabledBg;
                    FlatAppearance.MouseDownBackColor = Palette.DisabledBg;
                    return;
                }

                if (_kind == ButtonKind.Primary)
                {
                    BackColor = Palette.Primary;
                    ForeColor = Color.White;
                    FlatAppearance.BorderSize = 0;
                    FlatAppearance.BorderColor = Palette.Primary;
                    FlatAppearance.MouseOverBackColor = Palette.PrimaryHover;
                    FlatAppearance.MouseDownBackColor = Palette.PrimaryPressed;
                }
                else if (_kind == ButtonKind.Danger)
                {
                    BackColor = Palette.Danger;
                    ForeColor = Color.White;
                    FlatAppearance.BorderSize = 0;
                    FlatAppearance.BorderColor = Palette.Danger;
                    FlatAppearance.MouseOverBackColor = Palette.DangerHover;
                    FlatAppearance.MouseDownBackColor = Palette.DangerHover;
                }
                else
                {
                    BackColor = Color.White;
                    ForeColor = Palette.TextPrimary;
                    FlatAppearance.BorderSize = 1;
                    FlatAppearance.BorderColor = Palette.SecondaryBtnBorder;
                    FlatAppearance.MouseOverBackColor = Palette.SecondaryBtnHover;
                    FlatAppearance.MouseDownBackColor = Palette.CardBorder;
                }
            }
        }

        private sealed class StatusPill : Label
        {
            private Color _pillBorderColor = Palette.WarnBorder;

            public StatusPill()
            {
                AutoSize = true;
                BackColor = Palette.WarnSurface;
                ForeColor = Palette.WarnText;
                TextAlign = ContentAlignment.MiddleCenter;
            }

            public void SetState(bool connected, string text)
            {
                Text = text;
                if (connected)
                {
                    BackColor = Palette.SafeSurface;
                    ForeColor = Palette.SafeAccent;
                    _pillBorderColor = Palette.SafeBorder;
                }
                else
                {
                    BackColor = Palette.WarnSurface;
                    ForeColor = Palette.WarnText;
                    _pillBorderColor = Palette.WarnBorder;
                }
                Invalidate();
            }

            protected override void OnPaint(PaintEventArgs e)
            {
                base.OnPaint(e);
                using (Pen pen = new Pen(_pillBorderColor, 1.0f))
                {
                    e.Graphics.DrawRectangle(pen, 0, 0, Width - 1, Height - 1);
                }
            }
        }

        private const int MaxLogCharacters = 200000;
        private const string UrlDriverAssistant = "https://opensource.rock-chips.com/wiki_Rockusb";
        private const string UrlRkbin = "https://github.com/rockchip-linux/rkbin";
        private const string UrlPlatformTools = "https://developer.android.com/tools/releases/platform-tools";
        private const string UrlReleases = "https://github.com/zjm54321/sougo-e1-system/releases";

        private readonly IFlasherHost _host;
        private readonly ToolTip _toolTip;
        private readonly List<Font> _ownedFonts = new List<Font>();
        private float _dpiScale = 1.0f;

        private Font _fontBody;
        private Font _fontBodyBold;
        private Font _fontHint;
        private Font _fontCardTitle;
        private Font _fontAppTitle;
        private Font _fontMono;
        private Font _fontBadge;

        // Top header
        private StatusPill _headerDevicePill;
        private ModernButton _btnHeaderDetect;

        // Tab 1: Backup
        private Label _lblDevConnValue;
        private Label _lblDevModeValue;
        private Label _lblDevHwidValue;
        private Label _lblDevPathValue;
        private Label _lblDevSplStatusValue;
        private Label _lblDevSplHashValue;
        private ModernButton _btnDetectDevice;
        private TextBox _txtBackupDir;
        private ModernButton _btnBrowseBackupDir;
        private CheckBox _chkBackupUserdata;
        private CheckBox _chkBackupSdcard;
        private ModernButton _btnStartBackup;

        // Tab 2: Flash
        private CardPanel _cardSafety;
        private CheckBox _chkProtectIdb;
        private Label _lblProtectWarning;
        private CheckBox _chkSkipIdbIfSplMatches;
        private RadioButton _radPlanJson;
        private RadioButton _radSingleImage;
        private Label _lblFlashFileCaption;
        private TextBox _txtFlashPath;
        private ModernButton _btnBrowseFlashPath;
        private Label _lblSingleLbaCaption;
        private TextBox _txtSingleLba;
        private Label _lblSingleLbaHint;
        private RadioButton _radDdrStock;
        private RadioButton _radDdrExternal;
        private TextBox _txtCustomDdrPath;
        private ModernButton _btnBrowseDdr;
        private Label _lblDdrHash;
        private TextBox _txtUsbPlugPath;
        private ModernButton _btnBrowseUsbPlug;
        private Label _lblUsbPlugHash;
        private ModernButton _btnStartFlash;

        // Tab 3: ADB
        private TextBox _txtAdbPath;
        private ModernButton _btnBrowseAdb;
        private ModernButton _btnDetectAdb;
        private ModernButton _btnAdbDevices;
        private ModernButton _btnAdbRebootLoader;
        private ModernButton _btnAdbExportLog;
        private TextBox _txtAdbCommand;
        private ModernButton _btnAdbRun;
        private TextBox _txtAdbOutput;

        // Shared Bottom Dock
        private ProgressBar _progressBar;
        private Label _lblStatus;
        private Label _lblProgressPercent;
        private Label _lblSpeed;
        private TextBox _txtLog;

        // Runtime state
        private bool _ioBusy;
        private bool _detectBusy;
        private bool _adbBusy;
        private bool _suppressProtectConfirm;

        public MainForm(IFlasherHost host)
        {
            if (host == null)
            {
                throw new ArgumentNullException("host");
            }
            _host = host;
            _toolTip = new ToolTip();
            _toolTip.AutoPopDelay = 12000;
            _toolTip.InitialDelay = 300;
            _toolTip.ReshowDelay = 150;

            DetectDpiScale();
            InitializeFonts();
            InitializeLayout();
            InitializeDefaults();
        }

        private void DetectDpiScale()
        {
            try
            {
                using (Graphics g = CreateGraphics())
                {
                    if (g.DpiX > 0.0f)
                    {
                        _dpiScale = Math.Max(1.0f, g.DpiX / 96.0f);
                    }
                }
            }
            catch
            {
                _dpiScale = 1.0f;
            }
        }

        private int S(int px)
        {
            return (int)Math.Round(px * _dpiScale);
        }

        private Padding Pad(int left, int top, int right, int bottom)
        {
            return new Padding(S(left), S(top), S(right), S(bottom));
        }

        private void InitializeFonts()
        {
            string uiFamily = ResolveFontFamily(new string[] { "Microsoft YaHei UI", "Segoe UI", "Microsoft YaHei" }, SystemFonts.MessageBoxFont.Name);
            string monoFamily = ResolveFontFamily(new string[] { "Consolas", "Cascadia Mono", "Courier New" }, FontFamily.GenericMonospace.Name);

            _fontBody = TrackFont(new Font(uiFamily, 9.5f, FontStyle.Regular));
            _fontBodyBold = TrackFont(new Font(uiFamily, 9.5f, FontStyle.Bold));
            _fontHint = TrackFont(new Font(uiFamily, 8.5f, FontStyle.Regular));
            _fontCardTitle = TrackFont(new Font(uiFamily, 10.5f, FontStyle.Bold));
            _fontAppTitle = TrackFont(new Font(uiFamily, 13.0f, FontStyle.Bold));
            _fontMono = TrackFont(new Font(monoFamily, 9.0f, FontStyle.Regular));
            _fontBadge = TrackFont(new Font(uiFamily, 8.75f, FontStyle.Bold));
        }

        private Font TrackFont(Font font)
        {
            _ownedFonts.Add(font);
            return font;
        }

        private static string ResolveFontFamily(string[] candidates, string fallback)
        {
            for (int i = 0; i < candidates.Length; i++)
            {
                string name = candidates[i];
                try
                {
                    using (Font test = new Font(name, 9.0f, FontStyle.Regular))
                    {
                        if (string.Equals(test.Name, name, StringComparison.OrdinalIgnoreCase))
                        {
                            return name;
                        }
                    }
                }
                catch
                {
                    // Try next candidate.
                }
            }
            return fallback;
        }

        private void InitializeLayout()
        {
            SuspendLayout();

            Text = "搜狗 E1 固件刷入与救砖工具 (E1Flasher)";
            AutoScaleMode = AutoScaleMode.Dpi;
            Font = _fontBody;
            BackColor = Palette.Surface;
            ForeColor = Palette.TextPrimary;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(S(980), S(780));
            MinimumSize = new Size(S(840), S(640));

            Panel headerPanel = BuildHeaderBar();
            Panel bottomDock = BuildBottomDock();

            TabControl tabs = new TabControl();
            tabs.Dock = DockStyle.Fill;
            tabs.Font = _fontBody;
            tabs.Padding = new Point(S(14), S(7));

            TabPage tabBackup = new TabPage("初次提取（原厂备份）");
            tabBackup.BackColor = Palette.Surface;
            tabBackup.Controls.Add(BuildBackupTabContent());

            TabPage tabFlash = new TabPage("固件刷入与救砖");
            tabFlash.BackColor = Palette.Surface;
            tabFlash.Controls.Add(BuildFlashTabContent());

            TabPage tabAdb = new TabPage("简易 ADB 调试");
            tabAdb.BackColor = Palette.Surface;
            tabAdb.Controls.Add(BuildAdbTabContent());

            TabPage tabDownloads = new TabPage("驱动与闭源组件下载");
            tabDownloads.BackColor = Palette.Surface;
            tabDownloads.Controls.Add(BuildDownloadsTabContent());

            tabs.TabPages.Add(tabBackup);
            tabs.TabPages.Add(tabFlash);
            tabs.TabPages.Add(tabAdb);
            tabs.TabPages.Add(tabDownloads);

            Panel centerHost = new Panel();
            centerHost.Dock = DockStyle.Fill;
            centerHost.Padding = Pad(12, 10, 12, 8);
            centerHost.BackColor = Palette.Surface;
            centerHost.Controls.Add(tabs);

            // Dock Z-order: last added (highest index) docks outermost first.
            Controls.Add(centerHost);
            Controls.Add(bottomDock);
            Controls.Add(headerPanel);

            ResumeLayout(true);
        }

        private Panel BuildHeaderBar()
        {
            Panel header = new Panel();
            header.Dock = DockStyle.Top;
            header.AutoSize = true;
            header.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            header.BackColor = Palette.HeaderBg;
            header.Padding = Pad(16, 12, 16, 12);
            header.Paint += delegate(object sender, PaintEventArgs e)
            {
                using (Pen pen = new Pen(Palette.CardBorder, 1.0f))
                {
                    e.Graphics.DrawLine(pen, 0, header.Height - 1, header.Width, header.Height - 1);
                }
            };

            TableLayoutPanel layout = new TableLayoutPanel();
            layout.Dock = DockStyle.Top;
            layout.AutoSize = true;
            layout.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            layout.ColumnCount = 2;
            layout.RowCount = 1;
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

            TableLayoutPanel titleStack = new TableLayoutPanel();
            titleStack.Dock = DockStyle.Fill;
            titleStack.AutoSize = true;
            titleStack.ColumnCount = 1;
            titleStack.RowCount = 2;
            titleStack.Margin = new Padding(0);

            Label lblTitle = new Label();
            lblTitle.Text = "搜狗 E1 固件刷入与救砖工具";
            lblTitle.Font = _fontAppTitle;
            lblTitle.ForeColor = Palette.TextPrimary;
            lblTitle.AutoSize = true;
            lblTitle.Margin = Pad(0, 0, 0, 2);

            Label lblSubtitle = new Label();
            lblSubtitle.Text = "Rockchip RK3308 · 默认保护 IDB 引导区 · 刷入后完整 SHA-256 回读校验";
            lblSubtitle.Font = _fontHint;
            lblSubtitle.ForeColor = Palette.TextSecondary;
            lblSubtitle.AutoSize = true;
            lblSubtitle.Margin = new Padding(0);

            titleStack.Controls.Add(lblTitle, 0, 0);
            titleStack.Controls.Add(lblSubtitle, 0, 1);

            FlowLayoutPanel rightFlow = new FlowLayoutPanel();
            rightFlow.AutoSize = true;
            rightFlow.WrapContents = false;
            rightFlow.FlowDirection = FlowDirection.LeftToRight;
            rightFlow.Anchor = AnchorStyles.Right;
            rightFlow.Margin = Pad(12, 4, 0, 0);

            _headerDevicePill = new StatusPill();
            _headerDevicePill.Font = _fontBadge;
            _headerDevicePill.Padding = Pad(10, 4, 10, 4);
            _headerDevicePill.Margin = Pad(0, 3, 10, 0);
            _headerDevicePill.SetState(false, "未检测到设备");

            _btnHeaderDetect = CreateButton("检测设备", ButtonKind.Secondary, 92, 30);
            _btnHeaderDetect.Margin = new Padding(0);
            _btnHeaderDetect.Click += OnDetectDeviceClick;

            rightFlow.Controls.Add(_headerDevicePill);
            rightFlow.Controls.Add(_btnHeaderDetect);

            layout.Controls.Add(titleStack, 0, 0);
            layout.Controls.Add(rightFlow, 1, 0);
            header.Controls.Add(layout);
            return header;
        }

        private Panel CreateScrollablePage(out TableLayoutPanel stack)
        {
            Panel scroll = new Panel();
            scroll.Dock = DockStyle.Fill;
            scroll.AutoScroll = true;
            scroll.BackColor = Palette.Surface;
            scroll.Padding = Pad(14, 14, 18, 12);

            TableLayoutPanel inner = new TableLayoutPanel();
            inner.Dock = DockStyle.Top;
            inner.AutoSize = true;
            inner.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            inner.ColumnCount = 1;
            inner.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            inner.BackColor = Palette.Surface;

            scroll.Controls.Add(inner);
            stack = inner;
            return scroll;
        }

        private Control BuildBackupTabContent()
        {
            TableLayoutPanel stack;
            Panel scroll = CreateScrollablePage(out stack);

            // Card 1: Step-by-step instructions
            TableLayoutPanel stepGrid = new TableLayoutPanel();
            stepGrid.Dock = DockStyle.Top;
            stepGrid.AutoSize = true;
            stepGrid.ColumnCount = 4;
            stepGrid.RowCount = 1;
            stepGrid.Margin = Pad(0, 6, 0, 0);
            for (int i = 0; i < 4; i++)
            {
                stepGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 25.0f));
            }

            stepGrid.Controls.Add(BuildStepTile("1", "关机", "长按电源键彻底关闭设备，并拔掉 USB 线。"), 0, 0);
            stepGrid.Controls.Add(BuildStepTile("2", "按住音量键插 USB", "按住音量键不放，接入电脑 USB 口进入 Loader。"), 1, 0);
            stepGrid.Controls.Add(BuildStepTile("3", "检测设备", "点击「检测设备」，确认仅连接一台搜狗 E1。"), 2, 0);
            stepGrid.Controls.Add(BuildStepTile("4", "选择目录提取", "选择新的空保存目录，开始提取完整原厂固件。"), 3, 0);
            AddToStack(stack, CreateCard("操作步骤", Palette.Primary, stepGrid));

            // Card 2: Device Info Card
            TableLayoutPanel devLayout = new TableLayoutPanel();
            devLayout.Dock = DockStyle.Top;
            devLayout.AutoSize = true;
            devLayout.ColumnCount = 3;
            devLayout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            devLayout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            devLayout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            devLayout.Margin = Pad(0, 6, 0, 0);

            _lblDevConnValue = CreateValueLabel("未连接", _fontBodyBold, Palette.WarnText);
            _lblDevModeValue = CreateValueLabel("--", _fontBody, Palette.TextPrimary);
            _lblDevHwidValue = CreateValueLabel("--", _fontMono, Palette.TextPrimary);
            _lblDevPathValue = CreateValueLabel("--", _fontMono, Palette.TextSecondary);
            _lblDevSplStatusValue = CreateValueLabel("--", _fontBody, Palette.TextPrimary);
            _lblDevSplHashValue = CreateValueLabel("--", _fontMono, Palette.TextSecondary);

            AddKeyValueRow(devLayout, 0, "连接状态：", _lblDevConnValue);
            AddKeyValueRow(devLayout, 1, "当前模式：", _lblDevModeValue);
            AddKeyValueRow(devLayout, 2, "硬件 ID：", _lblDevHwidValue);
            AddKeyValueRow(devLayout, 3, "设备路径：", _lblDevPathValue);
            AddKeyValueRow(devLayout, 4, "SPL 状态：", _lblDevSplStatusValue);
            AddKeyValueRow(devLayout, 5, "SPL SHA-256：", _lblDevSplHashValue);

            _btnDetectDevice = CreateButton("检测设备", ButtonKind.Secondary, 110, 34);
            _btnDetectDevice.Margin = Pad(12, 0, 0, 0);
            _btnDetectDevice.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            _btnDetectDevice.Click += OnDetectDeviceClick;
            devLayout.Controls.Add(_btnDetectDevice, 2, 0);
            devLayout.SetRowSpan(_btnDetectDevice, 2);

            AddToStack(stack, CreateCard("设备连接状态", Color.Transparent, devLayout));

            // Card 3: Output directory & Backup options
            TableLayoutPanel optGrid = new TableLayoutPanel();
            optGrid.Dock = DockStyle.Top;
            optGrid.AutoSize = true;
            optGrid.ColumnCount = 3;
            optGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            optGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            optGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            optGrid.Margin = Pad(0, 6, 0, 0);

            Label lblOutDir = CreateFieldLabel("输出目录：");
            _txtBackupDir = CreateTextBox(false);
            _btnBrowseBackupDir = CreateButton("浏览目录...", ButtonKind.Secondary, 104, 30);
            _btnBrowseBackupDir.Click += OnBrowseBackupDirClick;

            optGrid.Controls.Add(lblOutDir, 0, 0);
            optGrid.Controls.Add(_txtBackupDir, 1, 0);
            optGrid.Controls.Add(_btnBrowseBackupDir, 2, 0);

            FlowLayoutPanel checkFlow = new FlowLayoutPanel();
            checkFlow.Dock = DockStyle.Fill;
            checkFlow.AutoSize = true;
            checkFlow.FlowDirection = FlowDirection.LeftToRight;
            checkFlow.WrapContents = true;
            checkFlow.Margin = Pad(0, 10, 0, 4);

            _chkBackupUserdata = new CheckBox();
            _chkBackupUserdata.Text = "备份 userdata (约 1 GiB)";
            _chkBackupUserdata.AutoSize = true;
            _chkBackupUserdata.Checked = false;
            _chkBackupUserdata.Margin = Pad(0, 0, 24, 4);

            _chkBackupSdcard = new CheckBox();
            _chkBackupSdcard.Text = "备份 sdcard (约 27 GiB)";
            _chkBackupSdcard.AutoSize = true;
            _chkBackupSdcard.Checked = false;
            _chkBackupSdcard.Margin = Pad(0, 0, 0, 4);

            checkFlow.Controls.Add(_chkBackupUserdata);
            checkFlow.Controls.Add(_chkBackupSdcard);
            optGrid.Controls.Add(checkFlow, 0, 1);
            optGrid.SetColumnSpan(checkFlow, 3);

            Label lblBackupHint = CreateWrapHintLabel(
                "说明：默认提取全部系统分区、主/备 GPT、IDB 头部与本机原厂 DDR (ddr_stock_v129.bin)，并自动生成 SHA256SUMS.txt 与 restore.json。" +
                "若设备已处于 Maskrom 或需指定 usbplug，将自动沿用「固件刷入与救砖」页中的 DDR / usbplug 配置。");
            lblBackupHint.Margin = Pad(0, 4, 0, 12);
            optGrid.Controls.Add(lblBackupHint, 0, 2);
            optGrid.SetColumnSpan(lblBackupHint, 3);

            FlowLayoutPanel actionRow = new FlowLayoutPanel();
            actionRow.Dock = DockStyle.Fill;
            actionRow.AutoSize = true;
            actionRow.FlowDirection = FlowDirection.RightToLeft;
            actionRow.Margin = new Padding(0);

            _btnStartBackup = CreateButton("开始提取原厂固件", ButtonKind.Primary, 178, 38);
            _btnStartBackup.Font = _fontBodyBold;
            _btnStartBackup.Click += OnStartBackupClick;
            actionRow.Controls.Add(_btnStartBackup);

            optGrid.Controls.Add(actionRow, 0, 3);
            optGrid.SetColumnSpan(actionRow, 3);

            AddToStack(stack, CreateCard("备份保存与分区选项", Color.Transparent, optGrid));

            return scroll;
        }

        private Control BuildStepTile(string number, string title, string desc)
        {
            Panel tile = new Panel();
            tile.Dock = DockStyle.Fill;
            tile.AutoSize = true;
            tile.BackColor = Palette.SubtleBg;
            tile.Padding = Pad(10, 8, 10, 10);
            tile.Margin = Pad(0, 0, 8, 0);

            TableLayoutPanel grid = new TableLayoutPanel();
            grid.Dock = DockStyle.Top;
            grid.AutoSize = true;
            grid.ColumnCount = 2;
            grid.RowCount = 2;
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));

            Label badge = new Label();
            badge.Text = number;
            badge.Font = _fontBadge;
            badge.ForeColor = Color.White;
            badge.BackColor = Palette.Primary;
            badge.TextAlign = ContentAlignment.MiddleCenter;
            badge.Size = new Size(S(22), S(22));
            badge.Margin = Pad(0, 0, 8, 4);

            Label lblTitle = new Label();
            lblTitle.Text = title;
            lblTitle.Font = _fontBodyBold;
            lblTitle.ForeColor = Palette.TextPrimary;
            lblTitle.AutoSize = true;
            lblTitle.Dock = DockStyle.Fill;
            lblTitle.TextAlign = ContentAlignment.MiddleLeft;
            lblTitle.Margin = Pad(0, 1, 0, 4);

            Label lblDesc = CreateWrapHintLabel(desc);
            lblDesc.Margin = Pad(0, 2, 0, 0);

            grid.Controls.Add(badge, 0, 0);
            grid.Controls.Add(lblTitle, 1, 0);
            grid.Controls.Add(lblDesc, 0, 1);
            grid.SetColumnSpan(lblDesc, 2);

            tile.Controls.Add(grid);
            return tile;
        }

        private Control BuildFlashTabContent()
        {
            TableLayoutPanel stack;
            Panel scroll = CreateScrollablePage(out stack);

            // Card 1: Safety / Anti-brick Protection
            TableLayoutPanel safetyGrid = new TableLayoutPanel();
            safetyGrid.Dock = DockStyle.Top;
            safetyGrid.AutoSize = true;
            safetyGrid.ColumnCount = 1;
            safetyGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            safetyGrid.Margin = Pad(0, 6, 0, 0);

            _chkProtectIdb = new CheckBox();
            _chkProtectIdb.Text = "防变砖保护（禁止写入 IDB LBA 34..0x1FFF）";
            _chkProtectIdb.Font = _fontBodyBold;
            _chkProtectIdb.ForeColor = Palette.SafeAccent;
            _chkProtectIdb.AutoSize = true;
            _chkProtectIdb.Checked = true;
            _chkProtectIdb.Margin = Pad(0, 0, 0, 6);
            _chkProtectIdb.CheckedChanged += OnProtectIdbCheckedChanged;

            _lblProtectWarning = CreateWrapHintLabel(
                "当前已启用硬件边界防变砖保护：任何覆盖 LBA 34..0x1FFF 的写入均会被拦截，保护出厂 DDR 与 Boot1。");
            _lblProtectWarning.Margin = Pad(22, 0, 0, 8);

            _chkSkipIdbIfSplMatches = new CheckBox();
            _chkSkipIdbIfSplMatches.Text = "仅在 SPL 版本不一致时更新 IDB";
            _chkSkipIdbIfSplMatches.Font = _fontBody;
            _chkSkipIdbIfSplMatches.ForeColor = Palette.TextPrimary;
            _chkSkipIdbIfSplMatches.AutoSize = true;
            _chkSkipIdbIfSplMatches.Checked = true;
            _chkSkipIdbIfSplMatches.Margin = Pad(0, 2, 0, 0);

            safetyGrid.Controls.Add(_chkProtectIdb, 0, 0);
            safetyGrid.Controls.Add(_lblProtectWarning, 0, 1);
            safetyGrid.Controls.Add(_chkSkipIdbIfSplMatches, 0, 2);

            _cardSafety = CreateCard("防变砖安全保护", Palette.SafeAccent, safetyGrid);
            AddToStack(stack, _cardSafety);

            // Card 2: Input Mode & Target File
            TableLayoutPanel inputGrid = new TableLayoutPanel();
            inputGrid.Dock = DockStyle.Top;
            inputGrid.AutoSize = true;
            inputGrid.ColumnCount = 3;
            inputGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            inputGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            inputGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            inputGrid.Margin = Pad(0, 6, 0, 0);

            FlowLayoutPanel modeFlow = new FlowLayoutPanel();
            modeFlow.Dock = DockStyle.Fill;
            modeFlow.AutoSize = true;
            modeFlow.WrapContents = true;
            modeFlow.Margin = Pad(0, 0, 0, 8);

            _radPlanJson = new RadioButton();
            _radPlanJson.Text = "JSON 分区方案";
            _radPlanJson.AutoSize = true;
            _radPlanJson.Checked = true;
            _radPlanJson.Margin = Pad(0, 0, 24, 4);
            _radPlanJson.CheckedChanged += OnFlashInputModeChanged;

            _radSingleImage = new RadioButton();
            _radSingleImage.Text = "单个镜像 / idbloader / kloader";
            _radSingleImage.AutoSize = true;
            _radSingleImage.Margin = Pad(0, 0, 0, 4);
            _radSingleImage.CheckedChanged += OnFlashInputModeChanged;

            modeFlow.Controls.Add(_radPlanJson);
            modeFlow.Controls.Add(_radSingleImage);
            inputGrid.Controls.Add(modeFlow, 0, 0);
            inputGrid.SetColumnSpan(modeFlow, 3);

            _lblFlashFileCaption = CreateFieldLabel("方案文件 (.json)：");
            _txtFlashPath = CreateTextBox(false);
            _btnBrowseFlashPath = CreateButton("浏览文件...", ButtonKind.Secondary, 104, 30);
            _btnBrowseFlashPath.Click += OnBrowseFlashPathClick;

            inputGrid.Controls.Add(_lblFlashFileCaption, 0, 1);
            inputGrid.Controls.Add(_txtFlashPath, 1, 1);
            inputGrid.Controls.Add(_btnBrowseFlashPath, 2, 1);

            _lblSingleLbaCaption = CreateFieldLabel("目标起始 LBA：");
            _lblSingleLbaCaption.Margin = Pad(0, 10, 8, 0);

            FlowLayoutPanel lbaFlow = new FlowLayoutPanel();
            lbaFlow.Dock = DockStyle.Fill;
            lbaFlow.AutoSize = true;
            lbaFlow.WrapContents = true;
            lbaFlow.Margin = Pad(0, 6, 0, 0);

            _txtSingleLba = CreateTextBox(true);
            _txtSingleLba.Width = S(170);
            _txtSingleLba.Dock = DockStyle.None;
            _txtSingleLba.Text = "0x2000";
            _txtSingleLba.Margin = Pad(0, 0, 12, 0);

            _lblSingleLbaHint = new Label();
            _lblSingleLbaHint.Text = "支持十进制或 0x 十六进制（例：0x2000 为 uboot；写 LBA 0x40 IDB 需先解除保护）";
            _lblSingleLbaHint.Font = _fontHint;
            _lblSingleLbaHint.ForeColor = Palette.TextSecondary;
            _lblSingleLbaHint.AutoSize = true;
            _lblSingleLbaHint.Margin = Pad(0, 6, 0, 0);

            lbaFlow.Controls.Add(_txtSingleLba);
            lbaFlow.Controls.Add(_lblSingleLbaHint);

            inputGrid.Controls.Add(_lblSingleLbaCaption, 0, 2);
            inputGrid.Controls.Add(lbaFlow, 1, 2);
            inputGrid.SetColumnSpan(lbaFlow, 2);

            AddToStack(stack, CreateCard("刷入模式与目标文件", Color.Transparent, inputGrid));

            // Card 3: Dual DDR & usbplug selector
            TableLayoutPanel ddrGrid = new TableLayoutPanel();
            ddrGrid.Dock = DockStyle.Top;
            ddrGrid.AutoSize = true;
            ddrGrid.ColumnCount = 3;
            ddrGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            ddrGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            ddrGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            ddrGrid.Margin = Pad(0, 6, 0, 0);

            FlowLayoutPanel ddrModeFlow = new FlowLayoutPanel();
            ddrModeFlow.Dock = DockStyle.Fill;
            ddrModeFlow.AutoSize = true;
            ddrModeFlow.WrapContents = true;
            ddrModeFlow.Margin = Pad(0, 0, 0, 8);

            _radDdrStock = new RadioButton();
            _radDdrStock.Text = "本机原厂提取 DDR V1.29（默认推荐）";
            _radDdrStock.AutoSize = true;
            _radDdrStock.Checked = true;
            _radDdrStock.Margin = Pad(0, 0, 24, 4);
            _radDdrStock.CheckedChanged += OnDdrSourceChanged;

            _radDdrExternal = new RadioButton();
            _radDdrExternal.Text = "外部下载 DDR (如 V2.07)";
            _radDdrExternal.AutoSize = true;
            _radDdrExternal.Margin = Pad(0, 0, 0, 4);
            _radDdrExternal.CheckedChanged += OnDdrSourceChanged;

            ddrModeFlow.Controls.Add(_radDdrStock);
            ddrModeFlow.Controls.Add(_radDdrExternal);
            ddrGrid.Controls.Add(ddrModeFlow, 0, 0);
            ddrGrid.SetColumnSpan(ddrModeFlow, 3);

            Label lblDdrPath = CreateFieldLabel("DDR 文件路径：");
            _txtCustomDdrPath = CreateTextBox(false);
            _txtCustomDdrPath.Leave += delegate { UpdateDdrSourceControls(); };
            _btnBrowseDdr = CreateButton("浏览 DDR...", ButtonKind.Secondary, 108, 30);
            _btnBrowseDdr.Click += OnBrowseDdrClick;

            ddrGrid.Controls.Add(lblDdrPath, 0, 1);
            ddrGrid.Controls.Add(_txtCustomDdrPath, 1, 1);
            ddrGrid.Controls.Add(_btnBrowseDdr, 2, 1);

            _lblDdrHash = CreateWrapHintLabel("原厂 V1.29 模式可留空自动查找同目录/最近备份目录，也可手动指定。");
            _lblDdrHash.Font = _fontHint;
            _lblDdrHash.Margin = Pad(0, 3, 0, 8);
            ddrGrid.Controls.Add(_lblDdrHash, 1, 2);
            ddrGrid.SetColumnSpan(_lblDdrHash, 2);

            Label lblUsbPlug = CreateFieldLabel("usbplug 路径：");
            _txtUsbPlugPath = CreateTextBox(false);
            _txtUsbPlugPath.Leave += delegate { UpdateFileHashLabel(_txtUsbPlugPath.Text, _lblUsbPlugHash, "留空则尝试自动查找程序同目录的 0x0472 usbplug 文件。"); };
            _btnBrowseUsbPlug = CreateButton("浏览 usbplug...", ButtonKind.Secondary, 108, 30);
            _btnBrowseUsbPlug.Click += OnBrowseUsbPlugClick;

            ddrGrid.Controls.Add(lblUsbPlug, 0, 3);
            ddrGrid.Controls.Add(_txtUsbPlugPath, 1, 3);
            ddrGrid.Controls.Add(_btnBrowseUsbPlug, 2, 3);

            _lblUsbPlugHash = CreateWrapHintLabel("留空则自动查找程序同目录的 0x0472 usbplug 文件。");
            _lblUsbPlugHash.Font = _fontHint;
            _lblUsbPlugHash.Margin = Pad(0, 3, 0, 4);
            ddrGrid.Controls.Add(_lblUsbPlugHash, 1, 4);
            ddrGrid.SetColumnSpan(_lblUsbPlugHash, 2);

            AddToStack(stack, CreateCard("双 DDR 引导与 usbplug 配置（RAM 初始化，不写 IDB）", Color.Transparent, ddrGrid));

            // Action bar
            Panel actionBar = new Panel();
            actionBar.Dock = DockStyle.Top;
            actionBar.AutoSize = true;
            actionBar.Padding = Pad(0, 2, 0, 8);
            actionBar.Margin = new Padding(0);

            TableLayoutPanel actionGrid = new TableLayoutPanel();
            actionGrid.Dock = DockStyle.Top;
            actionGrid.AutoSize = true;
            actionGrid.ColumnCount = 2;
            actionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            actionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

            Label lblFlashNote = CreateWrapHintLabel(
                "刷入完成后将逐扇区回读并验证 SHA-256；校验通过后不自动重启，请拔掉 USB 线再手动开机。");
            lblFlashNote.Margin = Pad(2, 8, 12, 0);

            _btnStartFlash = CreateButton("开始刷入并校验 SHA-256", ButtonKind.Primary, 210, 40);
            _btnStartFlash.Font = _fontBodyBold;
            _btnStartFlash.Click += OnStartFlashClick;

            actionGrid.Controls.Add(lblFlashNote, 0, 0);
            actionGrid.Controls.Add(_btnStartFlash, 1, 0);
            actionBar.Controls.Add(actionGrid);
            AddToStack(stack, actionBar);

            UpdateFlashModeControls();
            UpdateDdrSourceControls();
            UpdateSafetyPanelAppearance();

            return scroll;
        }

        private Control BuildAdbTabContent()
        {
            Panel container = new Panel();
            container.Dock = DockStyle.Fill;
            container.BackColor = Palette.Surface;
            container.Padding = Pad(14, 14, 14, 10);

            TableLayoutPanel root = new TableLayoutPanel();
            root.Dock = DockStyle.Fill;
            root.ColumnCount = 1;
            root.RowCount = 3;
            root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.Percent, 100.0f));

            // Card 1: adb.exe path
            TableLayoutPanel pathGrid = new TableLayoutPanel();
            pathGrid.Dock = DockStyle.Top;
            pathGrid.AutoSize = true;
            pathGrid.ColumnCount = 4;
            pathGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            pathGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            pathGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            pathGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            pathGrid.Margin = Pad(0, 6, 0, 0);

            Label lblAdb = CreateFieldLabel("adb.exe 路径：");
            _txtAdbPath = CreateTextBox(false);
            _btnBrowseAdb = CreateButton("浏览...", ButtonKind.Secondary, 84, 30);
            _btnBrowseAdb.Click += OnBrowseAdbClick;
            _btnDetectAdb = CreateButton("自动查找", ButtonKind.Secondary, 90, 30);
            _btnDetectAdb.Margin = Pad(6, 0, 0, 0);
            _btnDetectAdb.Click += OnRedetectAdbClick;

            pathGrid.Controls.Add(lblAdb, 0, 0);
            pathGrid.Controls.Add(_txtAdbPath, 1, 0);
            pathGrid.Controls.Add(_btnBrowseAdb, 2, 0);
            pathGrid.Controls.Add(_btnDetectAdb, 3, 0);
            CardPanel cardPath = CreateCard("ADB 工具路径", Color.Transparent, pathGrid);

            // Card 2: Quick Actions
            FlowLayoutPanel quickFlow = new FlowLayoutPanel();
            quickFlow.Dock = DockStyle.Top;
            quickFlow.AutoSize = true;
            quickFlow.WrapContents = true;
            quickFlow.Margin = Pad(0, 6, 0, 0);

            _btnAdbDevices = CreateButton("检测设备", ButtonKind.Secondary, 108, 32);
            _btnAdbDevices.Margin = Pad(0, 0, 8, 4);
            _btnAdbDevices.Click += OnAdbDevicesClick;

            _btnAdbRebootLoader = CreateButton("重启进 Loader", ButtonKind.Secondary, 126, 32);
            _btnAdbRebootLoader.Margin = Pad(0, 0, 8, 4);
            _btnAdbRebootLoader.Click += OnAdbRebootLoaderClick;

            _btnAdbExportLog = CreateButton("导出日志", ButtonKind.Secondary, 108, 32);
            _btnAdbExportLog.Margin = Pad(0, 0, 8, 4);
            _btnAdbExportLog.Click += OnAdbExportLogClick;

            ModernButton btnAdbShell = CreateButton("打开交互 Shell", ButtonKind.Primary, 132, 32);
            btnAdbShell.Margin = Pad(0, 0, 0, 4);
            btnAdbShell.Click += OnAdbOpenShellClick;

            quickFlow.Controls.Add(_btnAdbDevices);
            quickFlow.Controls.Add(_btnAdbRebootLoader);
            quickFlow.Controls.Add(_btnAdbExportLog);
            quickFlow.Controls.Add(btnAdbShell);
            CardPanel cardQuick = CreateCard("常用调试快捷操作", Color.Transparent, quickFlow);

            // Card 3: Command bar + dark monospace output
            CardPanel cardConsole = new CardPanel();
            cardConsole.Dock = DockStyle.Fill;
            cardConsole.Margin = new Padding(0);
            cardConsole.Padding = Pad(16, 12, 16, 14);

            TableLayoutPanel consoleGrid = new TableLayoutPanel();
            consoleGrid.Dock = DockStyle.Fill;
            consoleGrid.ColumnCount = 1;
            consoleGrid.RowCount = 3;
            consoleGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            consoleGrid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            consoleGrid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            consoleGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 100.0f));

            Label lblConsoleTitle = new Label();
            lblConsoleTitle.Text = "命令执行与输出";
            lblConsoleTitle.Font = _fontCardTitle;
            lblConsoleTitle.ForeColor = Palette.TextPrimary;
            lblConsoleTitle.AutoSize = true;
            lblConsoleTitle.Margin = Pad(0, 0, 0, 8);

            TableLayoutPanel cmdBar = new TableLayoutPanel();
            cmdBar.Dock = DockStyle.Top;
            cmdBar.AutoSize = true;
            cmdBar.ColumnCount = 4;
            cmdBar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            cmdBar.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            cmdBar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            cmdBar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            cmdBar.Margin = Pad(0, 0, 0, 8);

            Label lblPrefix = new Label();
            lblPrefix.Text = "adb shell";
            lblPrefix.Font = _fontMono;
            lblPrefix.ForeColor = Palette.TextSecondary;
            lblPrefix.BackColor = Palette.SubtleBg;
            lblPrefix.AutoSize = true;
            lblPrefix.Padding = Pad(8, 6, 8, 6);
            lblPrefix.Margin = Pad(0, 0, 8, 0);

            _txtAdbCommand = CreateTextBox(true);
            _txtAdbCommand.KeyDown += OnAdbCommandKeyDown;
            _toolTip.SetToolTip(_txtAdbCommand, "输入 shell 命令（例如 uname -a、df -h），按回车执行；若以 adb 开头则按原始参数执行。");

            _btnAdbRun = CreateButton("执行", ButtonKind.Primary, 80, 30);
            _btnAdbRun.Margin = Pad(8, 0, 6, 0);
            _btnAdbRun.Click += OnAdbRunCustomClick;

            ModernButton btnAdbClear = CreateButton("清空输出", ButtonKind.Secondary, 88, 30);
            btnAdbClear.Margin = new Padding(0);
            btnAdbClear.Click += delegate { _txtAdbOutput.Clear(); };

            cmdBar.Controls.Add(lblPrefix, 0, 0);
            cmdBar.Controls.Add(_txtAdbCommand, 1, 0);
            cmdBar.Controls.Add(_btnAdbRun, 2, 0);
            cmdBar.Controls.Add(btnAdbClear, 3, 0);

            _txtAdbOutput = new TextBox();
            _txtAdbOutput.Dock = DockStyle.Fill;
            _txtAdbOutput.Multiline = true;
            _txtAdbOutput.ReadOnly = true;
            _txtAdbOutput.WordWrap = false;
            _txtAdbOutput.ScrollBars = ScrollBars.Both;
            _txtAdbOutput.Font = _fontMono;
            _txtAdbOutput.BackColor = Palette.TerminalBg;
            _txtAdbOutput.ForeColor = Palette.TerminalFg;
            _txtAdbOutput.BorderStyle = BorderStyle.FixedSingle;

            consoleGrid.Controls.Add(lblConsoleTitle, 0, 0);
            consoleGrid.Controls.Add(cmdBar, 0, 1);
            consoleGrid.Controls.Add(_txtAdbOutput, 0, 2);
            cardConsole.Controls.Add(consoleGrid);

            root.Controls.Add(cardPath, 0, 0);
            root.Controls.Add(cardQuick, 0, 1);
            root.Controls.Add(cardConsole, 0, 2);

            container.Controls.Add(root);
            return container;
        }

        private Control BuildDownloadsTabContent()
        {
            TableLayoutPanel stack;
            Panel scroll = CreateScrollablePage(out stack);

            AddToStack(stack, BuildDownloadCard(
                "Rockchip DriverAssistant",
                "安装 Rockchip 官方 USB 驱动。安装完成后，请在 Windows 设备管理器中确认设备使用 rockusb.sys（请勿用 Zadig 替换为 WinUSB 或 libusb）。",
                UrlDriverAssistant));

            AddToStack(stack, BuildDownloadCard(
                "Rockchip rkbin (DDR V1.29/V2.07 & usbplug)",
                "获取 RK3308 的 0x0472 usbplug 与公开 0x0471 DDR 文件。请保存到程序同目录或独立组件目录，勿将专有二进制提交到源码仓库。",
                UrlRkbin));

            AddToStack(stack, BuildDownloadCard(
                "Google Android platform-tools (adb.exe)",
                "下载 Google 官方 platform-tools，解压至 C:\\platform-tools 或程序同级 adb 目录（保留 adb.exe 及其同目录 DLL）。",
                UrlPlatformTools));

            AddToStack(stack, BuildDownloadCard(
                "本项目 Releases (含原厂恢复包 v0.0.0)",
                "获取搜狗 E1 原厂恢复包 (v0.0.0) 及最新系统固件发布包，解压到仓库外目录后在「固件刷入与救砖」页选择 JSON 方案或镜像。",
                UrlReleases));

            TableLayoutPanel guideGrid = new TableLayoutPanel();
            guideGrid.Dock = DockStyle.Top;
            guideGrid.AutoSize = true;
            guideGrid.ColumnCount = 1;
            guideGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            guideGrid.Margin = Pad(0, 6, 0, 0);

            Label p1 = CreateWrapBodyLabel(
                "1. 本机原厂提取 DDR（V1.29，默认首选）：在「初次提取」中直接从本机 LBA 64 IDB 提取生成 ddr_stock_v129.bin，" +
                "与设备出厂内存颗粒时序完全一致。公开 rkbin 仓库不保证保留 V1.29，因此常规备份、刷入与原厂恢复优先使用本机提取件。");
            p1.Margin = Pad(0, 0, 0, 6);

            Label p2 = CreateWrapBodyLabel(
                "2. 外部下载 DDR（如 V2.07）：仅当设备首次即处于裸 Maskrom（尚未提取原厂件）、原厂 DDR 初始化失败或做兼容性排查时手动切换。" +
                "本工具不会在两种模式之间静默回退；通过 RAM 上传的 DDR 不会改写闪存 IDB，日常刷入请始终保持「防变砖保护」勾选。");
            p2.Margin = new Padding(0);

            guideGrid.Controls.Add(p1, 0, 0);
            guideGrid.Controls.Add(p2, 0, 1);
            AddToStack(stack, CreateCard("DDR 版本选择说明（V1.29 与 V2.07）", Palette.Primary, guideGrid));

            return scroll;
        }

        private CardPanel BuildDownloadCard(string title, string description, string url)
        {
            CardPanel card = new CardPanel();
            card.Dock = DockStyle.Top;
            card.AutoSize = true;
            card.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            card.Padding = Pad(16, 12, 16, 12);
            card.Margin = Pad(0, 0, 0, 12);

            TableLayoutPanel grid = new TableLayoutPanel();
            grid.Dock = DockStyle.Top;
            grid.AutoSize = true;
            grid.ColumnCount = 2;
            grid.RowCount = 3;
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

            Label lblTitle = new Label();
            lblTitle.Text = title;
            lblTitle.Font = _fontCardTitle;
            lblTitle.ForeColor = Palette.TextPrimary;
            lblTitle.AutoSize = true;
            lblTitle.Margin = Pad(0, 0, 12, 4);

            Label lblDesc = CreateWrapBodyLabel(description);
            lblDesc.Margin = Pad(0, 0, 12, 4);

            Label lblUrl = new Label();
            lblUrl.Text = url;
            lblUrl.Font = _fontMono;
            lblUrl.ForeColor = Palette.Primary;
            lblUrl.AutoSize = true;
            lblUrl.Margin = new Padding(0);

            ModernButton btnGo = CreateButton("前往下载", ButtonKind.Primary, 108, 34);
            btnGo.Anchor = AnchorStyles.Right;
            btnGo.Margin = Pad(12, 6, 0, 0);
            btnGo.Click += delegate
            {
                OpenExternalUrl(url, title);
            };

            grid.Controls.Add(lblTitle, 0, 0);
            grid.Controls.Add(lblDesc, 0, 1);
            grid.Controls.Add(lblUrl, 0, 2);
            grid.Controls.Add(btnGo, 1, 0);
            grid.SetRowSpan(btnGo, 3);

            card.Controls.Add(grid);
            return card;
        }

        private Panel BuildBottomDock()
        {
            Panel dock = new Panel();
            dock.Dock = DockStyle.Bottom;
            dock.Height = S(205);
            dock.BackColor = Palette.Card;
            dock.Padding = Pad(16, 10, 16, 12);
            dock.Paint += delegate(object sender, PaintEventArgs e)
            {
                using (Pen pen = new Pen(Palette.CardBorder, 1.0f))
                {
                    e.Graphics.DrawLine(pen, 0, 0, dock.Width, 0);
                }
            };

            TableLayoutPanel grid = new TableLayoutPanel();
            grid.Dock = DockStyle.Fill;
            grid.ColumnCount = 1;
            grid.RowCount = 4;
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            grid.RowStyles.Add(new RowStyle(SizeType.Percent, 100.0f));

            // Row 0: Status + Percent + Speed
            TableLayoutPanel statusBar = new TableLayoutPanel();
            statusBar.Dock = DockStyle.Top;
            statusBar.AutoSize = true;
            statusBar.ColumnCount = 3;
            statusBar.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            statusBar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            statusBar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            statusBar.Margin = Pad(0, 0, 0, 4);

            _lblStatus = new Label();
            _lblStatus.Text = "就绪";
            _lblStatus.Font = _fontBodyBold;
            _lblStatus.ForeColor = Palette.TextPrimary;
            _lblStatus.AutoSize = true;
            _lblStatus.Dock = DockStyle.Fill;
            _lblStatus.Margin = new Padding(0);

            _lblProgressPercent = new Label();
            _lblProgressPercent.Text = "0%";
            _lblProgressPercent.Font = _fontMono;
            _lblProgressPercent.ForeColor = Palette.Primary;
            _lblProgressPercent.AutoSize = true;
            _lblProgressPercent.Margin = Pad(12, 2, 16, 0);

            _lblSpeed = new Label();
            _lblSpeed.Text = "速率: 0.0 MiB/s";
            _lblSpeed.Font = _fontMono;
            _lblSpeed.ForeColor = Palette.TextSecondary;
            _lblSpeed.AutoSize = true;
            _lblSpeed.Margin = Pad(0, 2, 0, 0);

            statusBar.Controls.Add(_lblStatus, 0, 0);
            statusBar.Controls.Add(_lblProgressPercent, 1, 0);
            statusBar.Controls.Add(_lblSpeed, 2, 0);

            // Row 1: ProgressBar
            _progressBar = new ProgressBar();
            _progressBar.Dock = DockStyle.Top;
            _progressBar.Minimum = 0;
            _progressBar.Maximum = 100;
            _progressBar.Value = 0;
            _progressBar.Height = S(14);
            _progressBar.Style = ProgressBarStyle.Continuous;
            _progressBar.Margin = Pad(0, 2, 0, 8);

            // Row 2: Log header + Clear button
            TableLayoutPanel logHeader = new TableLayoutPanel();
            logHeader.Dock = DockStyle.Top;
            logHeader.AutoSize = true;
            logHeader.ColumnCount = 2;
            logHeader.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            logHeader.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            logHeader.Margin = Pad(0, 0, 0, 4);

            Label lblLogTitle = new Label();
            lblLogTitle.Text = "运行日志";
            lblLogTitle.Font = _fontHint;
            lblLogTitle.ForeColor = Palette.TextSecondary;
            lblLogTitle.AutoSize = true;
            lblLogTitle.Margin = Pad(0, 5, 0, 0);

            ModernButton btnClearLog = CreateButton("清空日志", ButtonKind.Secondary, 82, 24);
            btnClearLog.Font = _fontHint;
            btnClearLog.Margin = new Padding(0);
            btnClearLog.Click += delegate { _txtLog.Clear(); };

            logHeader.Controls.Add(lblLogTitle, 0, 0);
            logHeader.Controls.Add(btnClearLog, 1, 0);

            // Row 3: Monospace log box
            _txtLog = new TextBox();
            _txtLog.Dock = DockStyle.Fill;
            _txtLog.Multiline = true;
            _txtLog.ReadOnly = true;
            _txtLog.WordWrap = true;
            _txtLog.ScrollBars = ScrollBars.Vertical;
            _txtLog.Font = _fontMono;
            _txtLog.BackColor = Palette.LogBg;
            _txtLog.ForeColor = Palette.TextPrimary;
            _txtLog.BorderStyle = BorderStyle.FixedSingle;

            grid.Controls.Add(statusBar, 0, 0);
            grid.Controls.Add(_progressBar, 0, 1);
            grid.Controls.Add(logHeader, 0, 2);
            grid.Controls.Add(_txtLog, 0, 3);

            dock.Controls.Add(grid);
            return dock;
        }

        private CardPanel CreateCard(string title, Color accentStripe, Control body)
        {
            CardPanel card = new CardPanel();
            card.Dock = DockStyle.Top;
            card.AutoSize = true;
            card.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            card.AccentStripeColor = accentStripe;
            card.Margin = Pad(0, 0, 0, 12);
            card.Padding = accentStripe != Color.Transparent ? Pad(20, 12, 16, 14) : Pad(16, 12, 16, 14);

            TableLayoutPanel frame = new TableLayoutPanel();
            frame.Dock = DockStyle.Top;
            frame.AutoSize = true;
            frame.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            frame.ColumnCount = 1;
            frame.RowCount = 2;
            frame.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100.0f));
            frame.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            frame.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            frame.Margin = new Padding(0);

            Label lblTitle = new Label();
            lblTitle.Text = title;
            lblTitle.Font = _fontCardTitle;
            lblTitle.ForeColor = Palette.TextPrimary;
            lblTitle.AutoSize = true;
            lblTitle.Margin = Pad(0, 0, 0, 4);

            frame.Controls.Add(lblTitle, 0, 0);
            frame.Controls.Add(body, 0, 1);
            card.Controls.Add(frame);
            return card;
        }

        private static void AddToStack(TableLayoutPanel stack, Control control)
        {
            int row = stack.RowCount;
            stack.RowCount = row + 1;
            stack.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            stack.Controls.Add(control, 0, row);
        }

        private void AddKeyValueRow(TableLayoutPanel grid, int row, string caption, Label valueLabel)
        {
            grid.RowCount = Math.Max(grid.RowCount, row + 1);
            grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));

            Label lblKey = new Label();
            lblKey.Text = caption;
            lblKey.Font = _fontBody;
            lblKey.ForeColor = Palette.TextSecondary;
            lblKey.AutoSize = true;
            lblKey.Margin = Pad(0, 2, 8, 4);

            grid.Controls.Add(lblKey, 0, row);
            grid.Controls.Add(valueLabel, 1, row);
        }

        private Label CreateValueLabel(string text, Font font, Color color)
        {
            Label label = new Label();
            label.Text = text;
            label.Font = font;
            label.ForeColor = color;
            label.AutoSize = true;
            label.Dock = DockStyle.Fill;
            label.Margin = Pad(0, 2, 0, 4);
            return label;
        }

        private Label CreateFieldLabel(string text)
        {
            Label label = new Label();
            label.Text = text;
            label.Font = _fontBody;
            label.ForeColor = Palette.TextPrimary;
            label.AutoSize = true;
            label.TextAlign = ContentAlignment.MiddleLeft;
            label.Margin = Pad(0, 6, 8, 0);
            return label;
        }

        private Label CreateWrapHintLabel(string text)
        {
            Label label = new Label();
            label.Text = text;
            label.Font = _fontHint;
            label.ForeColor = Palette.TextSecondary;
            label.AutoSize = true;
            label.Dock = DockStyle.Fill;
            return label;
        }

        private Label CreateWrapBodyLabel(string text)
        {
            Label label = new Label();
            label.Text = text;
            label.Font = _fontBody;
            label.ForeColor = Palette.TextPrimary;
            label.AutoSize = true;
            label.Dock = DockStyle.Fill;
            return label;
        }

        private TextBox CreateTextBox(bool monospace)
        {
            TextBox tb = new TextBox();
            tb.Dock = DockStyle.Fill;
            tb.Font = monospace ? _fontMono : _fontBody;
            tb.BorderStyle = BorderStyle.FixedSingle;
            tb.Margin = Pad(0, 2, 8, 2);
            return tb;
        }

        private ModernButton CreateButton(string text, ButtonKind kind, int width, int height)
        {
            ModernButton btn = new ModernButton();
            btn.Text = text;
            btn.Kind = kind;
            btn.Font = _fontBody;
            btn.Padding = Pad(10, 2, 10, 2);
            btn.MinimumSize = new Size(S(width), S(height));
            btn.Margin = new Padding(0);
            return btn;
        }

        private void InitializeDefaults()
        {
            string docs = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
            string baseDir = string.IsNullOrEmpty(docs) ? AppDomain.CurrentDomain.BaseDirectory : Path.Combine(docs, "E1Flasher");
            _txtBackupDir.Text = Path.Combine(baseDir, "backup-" + DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture));

            ResolveAdbPathIntoBox(false);
            AppendLog("E1Flasher 已就绪。默认开启 IDB 防变砖保护 (LBA 34..0x1FFF)。");
        }

        protected override void OnLoad(EventArgs e)
        {
            base.OnLoad(e);
            Rectangle wa = Screen.FromControl(this).WorkingArea;
            if (Width > wa.Width - 20 || Height > wa.Height - 20)
            {
                Size = new Size(
                    Math.Min(Width, Math.Max(MinimumSize.Width, wa.Width - 20)),
                    Math.Min(Height, Math.Max(MinimumSize.Height, wa.Height - 20)));
                CenterToScreen();
            }
        }

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            TriggerDeviceDetect(true);
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (_ioBusy)
            {
                DialogResult answer = MessageBox.Show(
                    this,
                    "当前正在执行固件提取或刷入操作，强制关闭可能导致传输中断或数据不完整。\r\n\r\n确定要强行退出吗？",
                    "操作进行中",
                    MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning,
                    MessageBoxDefaultButton.Button2);
                if (answer != DialogResult.Yes)
                {
                    e.Cancel = true;
                    return;
                }
            }
            base.OnFormClosing(e);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                if (_toolTip != null)
                {
                    _toolTip.Dispose();
                }
                for (int i = 0; i < _ownedFonts.Count; i++)
                {
                    _ownedFonts[i].Dispose();
                }
                _ownedFonts.Clear();
            }
            base.Dispose(disposing);
        }

        // --- UI Thread Marshaling ---

        private void MarshalToUi(Action action)
        {
            if (action == null || IsDisposed || Disposing)
            {
                return;
            }
            try
            {
                if (!IsHandleCreated)
                {
                    return;
                }
                if (InvokeRequired)
                {
                    BeginInvoke(action);
                }
                else
                {
                    action();
                }
            }
            catch (ObjectDisposedException)
            {
            }
            catch (InvalidOperationException)
            {
            }
        }

        private void AppendLog(string message)
        {
            if (string.IsNullOrEmpty(message))
            {
                return;
            }
            MarshalToUi(delegate
            {
                if (_txtLog == null || _txtLog.IsDisposed)
                {
                    return;
                }
                string stamp = DateTime.Now.ToString("HH:mm:ss", CultureInfo.InvariantCulture);
                string line = string.Format(CultureInfo.InvariantCulture, "[{0}] {1}{2}", stamp, message, Environment.NewLine);
                if (_txtLog.TextLength > MaxLogCharacters)
                {
                    _txtLog.Clear();
                    _txtLog.AppendText("[日志已自动截断早期记录以保持界面流畅]" + Environment.NewLine);
                }
                _txtLog.AppendText(line);
                _txtLog.SelectionStart = _txtLog.TextLength;
                _txtLog.ScrollToCaret();
            });
        }

        private void UpdateProgressUi(int percent, string status, double speedMiBps)
        {
            MarshalToUi(delegate
            {
                int clamped = Math.Max(0, Math.Min(100, percent));
                _progressBar.Value = clamped;
                _lblProgressPercent.Text = string.Format(CultureInfo.InvariantCulture, "{0}%", clamped);
                if (!string.IsNullOrEmpty(status))
                {
                    _lblStatus.Text = status;
                }
                double safeSpeed = (double.IsNaN(speedMiBps) || double.IsInfinity(speedMiBps) || speedMiBps < 0.0) ? 0.0 : speedMiBps;
                _lblSpeed.Text = string.Format(CultureInfo.InvariantCulture, "速率: {0:F1} MiB/s", safeSpeed);
            });
        }

        private void SetIoBusy(bool busy, string statusText)
        {
            _ioBusy = busy;
            _btnStartBackup.Enabled = !busy;
            _btnStartFlash.Enabled = !busy;
            _btnDetectDevice.Enabled = !busy && !_detectBusy;
            _btnHeaderDetect.Enabled = !busy && !_detectBusy;
            _txtBackupDir.Enabled = !busy;
            _btnBrowseBackupDir.Enabled = !busy;
            _chkBackupUserdata.Enabled = !busy;
            _chkBackupSdcard.Enabled = !busy;

            _chkProtectIdb.Enabled = !busy;
            _chkSkipIdbIfSplMatches.Enabled = !busy;
            _radPlanJson.Enabled = !busy;
            _radSingleImage.Enabled = !busy;
            _txtFlashPath.Enabled = !busy;
            _btnBrowseFlashPath.Enabled = !busy;
            _txtSingleLba.Enabled = !busy && _radSingleImage.Checked;
            _radDdrStock.Enabled = !busy;
            _radDdrExternal.Enabled = !busy;
            _txtCustomDdrPath.Enabled = !busy;
            _btnBrowseDdr.Enabled = !busy;
            _txtUsbPlugPath.Enabled = !busy;
            _btnBrowseUsbPlug.Enabled = !busy;

            if (!string.IsNullOrEmpty(statusText))
            {
                _lblStatus.Text = statusText;
            }
        }

        private void SetAdbBusy(bool busy)
        {
            _adbBusy = busy;
            _btnAdbDevices.Enabled = !busy;
            _btnAdbRebootLoader.Enabled = !busy;
            _btnAdbExportLog.Enabled = !busy;
            _btnAdbRun.Enabled = !busy;
            _txtAdbPath.Enabled = !busy;
            _btnBrowseAdb.Enabled = !busy;
            _btnDetectAdb.Enabled = !busy;
        }

        // --- Device Detection ---

        private void OnDetectDeviceClick(object sender, EventArgs e)
        {
            TriggerDeviceDetect(false);
        }

        private void TriggerDeviceDetect(bool silentWhenDisconnected)
        {
            if (_ioBusy || _detectBusy)
            {
                return;
            }
            _detectBusy = true;
            _btnDetectDevice.Enabled = false;
            _btnHeaderDetect.Enabled = false;
            _lblDevConnValue.Text = "正在检测...";
            _lblDevConnValue.ForeColor = Palette.TextSecondary;

            ThreadPool.QueueUserWorkItem(delegate
            {
                DeviceInfo info = null;
                Exception error = null;
                try
                {
                    info = _host.DetectDevice();
                }
                catch (Exception ex)
                {
                    error = ex;
                }

                MarshalToUi(delegate
                {
                    _detectBusy = false;
                    _btnDetectDevice.Enabled = !_ioBusy;
                    _btnHeaderDetect.Enabled = !_ioBusy;

                    if (error != null)
                    {
                        ApplyDeviceInfo(null);
                        AppendLog("设备检测失败：" + error.Message);
                        return;
                    }

                    ApplyDeviceInfo(info);
                    if (info != null && info.Connected)
                    {
                        AppendLog(string.Format(
                            CultureInfo.InvariantCulture,
                            "检测到设备：模式={0}，硬件ID={1}，SPL={2}",
                            NonEmptyOrDash(info.Mode),
                            NonEmptyOrDash(info.HardwareId),
                            NonEmptyOrDash(info.SplStatus)));
                    }
                    else if (!silentWhenDisconnected)
                    {
                        AppendLog("未检测到处于 Loader 或 Maskrom 模式的搜狗 E1 设备。请确认已安装 rockusb.sys 并按住音量键插入 USB。");
                    }
                });
            });
        }

        private void ApplyDeviceInfo(DeviceInfo info)
        {
            if (info == null || !info.Connected)
            {
                _lblDevConnValue.Text = "未连接";
                _lblDevConnValue.ForeColor = Palette.WarnText;
                _lblDevModeValue.Text = "--";
                _lblDevHwidValue.Text = "--";
                _lblDevPathValue.Text = "--";
                _lblDevSplStatusValue.Text = "--";
                _lblDevSplHashValue.Text = "--";
                _headerDevicePill.SetState(false, "未检测到设备");
                return;
            }

            string modeText = NonEmptyOrDash(info.Mode);
            _lblDevConnValue.Text = "已连接";
            _lblDevConnValue.ForeColor = Palette.SafeAccent;
            _lblDevModeValue.Text = modeText;
            _lblDevHwidValue.Text = NonEmptyOrDash(info.HardwareId);
            _lblDevPathValue.Text = NonEmptyOrDash(info.DevicePath);
            _lblDevSplStatusValue.Text = NonEmptyOrDash(info.SplStatus);
            _lblDevSplHashValue.Text = NonEmptyOrDash(info.SplSha256);
            _headerDevicePill.SetState(true, "已连接 · " + modeText);
        }

        private static string NonEmptyOrDash(string value)
        {
            return string.IsNullOrWhiteSpace(value) ? "--" : value.Trim();
        }

        // --- Tab 1: Backup Handlers ---

        private void OnBrowseBackupDirClick(object sender, EventArgs e)
        {
            using (FolderBrowserDialog dialog = new FolderBrowserDialog())
            {
                dialog.Description = "请选择用于保存原厂备份的目录（建议选择仓库外的新空目录）";
                dialog.ShowNewFolderButton = true;
                if (!string.IsNullOrWhiteSpace(_txtBackupDir.Text))
                {
                    string current = _txtBackupDir.Text.Trim();
                    if (Directory.Exists(current))
                    {
                        dialog.SelectedPath = current;
                    }
                    else
                    {
                        string parent = Path.GetDirectoryName(current);
                        if (!string.IsNullOrEmpty(parent) && Directory.Exists(parent))
                        {
                            dialog.SelectedPath = parent;
                        }
                    }
                }
                if (dialog.ShowDialog(this) == DialogResult.OK)
                {
                    _txtBackupDir.Text = dialog.SelectedPath;
                }
            }
        }

        private void OnStartBackupClick(object sender, EventArgs e)
        {
            if (_ioBusy)
            {
                return;
            }

            string outDir = _txtBackupDir.Text != null ? _txtBackupDir.Text.Trim() : string.Empty;
            if (string.IsNullOrEmpty(outDir))
            {
                MessageBox.Show(this, "请先选择备份输出目录。", "提示", MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }

            DdrSourceKind ddrSource = _radDdrExternal.Checked ? DdrSourceKind.ExternalDownloaded : DdrSourceKind.StockExtractedV129;
            string customDdr = _txtCustomDdrPath.Text != null ? _txtCustomDdrPath.Text.Trim() : string.Empty;
            string usbPlug = _txtUsbPlugPath.Text != null ? _txtUsbPlugPath.Text.Trim() : string.Empty;

            if (ddrSource == DdrSourceKind.ExternalDownloaded && string.IsNullOrEmpty(customDdr))
            {
                MessageBox.Show(
                    this,
                    "当前在「固件刷入与救砖」页选择了外部下载 DDR 模式，但尚未指定 DDR 文件路径。\r\n请先选择外部 DDR 文件，或切换回「本机原厂提取 DDR V1.29」。",
                    "缺少外部 DDR 文件",
                    MessageBoxButtons.OK,
                    MessageBoxIcon.Warning);
                return;
            }

            BackupOptions opt = new BackupOptions();
            opt.OutputDir = outDir;
            opt.IncludeUserdata = _chkBackupUserdata.Checked;
            opt.IncludeSdcard = _chkBackupSdcard.Checked;
            opt.DdrSource = ddrSource;
            opt.CustomDdrPath = customDdr;
            opt.UsbPlugPath = usbPlug;

            UpdateProgressUi(0, "正在启动原厂固件提取...", 0.0);
            SetIoBusy(true, "正在提取原厂固件...");
            AppendLog(string.Format(
                CultureInfo.InvariantCulture,
                "开始原厂备份 -> 目录: {0} (userdata={1}, sdcard={2})",
                opt.OutputDir,
                opt.IncludeUserdata ? "是" : "否",
                opt.IncludeSdcard ? "是" : "否"));

            try
            {
                _host.StartBackup(
                    opt,
                    delegate(int pct, string msg, double speed)
                    {
                        UpdateProgressUi(pct, msg, speed);
                    },
                    delegate(string line)
                    {
                        AppendLog(line);
                    },
                    delegate(bool ok, string summary)
                    {
                        MarshalToUi(delegate
                        {
                            SetIoBusy(false, ok ? "原厂固件提取完成" : "原厂固件提取失败");
                            if (ok)
                            {
                                UpdateProgressUi(100, "原厂固件提取完成", 0.0);
                                AppendLog("完成：" + NonEmptyOrDash(summary));
                                MessageBox.Show(
                                    this,
                                    string.IsNullOrWhiteSpace(summary) ? "原厂固件提取完成，已生成 SHA256SUMS.txt 与 restore.json。" : summary,
                                    "提取成功",
                                    MessageBoxButtons.OK,
                                    MessageBoxIcon.Information);
                            }
                            else
                            {
                                AppendLog("失败：" + NonEmptyOrDash(summary));
                                MessageBox.Show(
                                    this,
                                    string.IsNullOrWhiteSpace(summary) ? "提取过程中发生错误，请查看下方运行日志。" : summary,
                                    "提取失败",
                                    MessageBoxButtons.OK,
                                    MessageBoxIcon.Error);
                            }
                        });
                    });
            }
            catch (Exception ex)
            {
                SetIoBusy(false, "启动备份失败");
                AppendLog("启动备份异常：" + ex.Message);
                MessageBox.Show(this, "启动备份失败：" + ex.Message, "错误", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        // --- Tab 2: Flash Handlers ---

        private void OnProtectIdbCheckedChanged(object sender, EventArgs e)
        {
            if (_suppressProtectConfirm)
            {
                return;
            }

            if (!_chkProtectIdb.Checked)
            {
                DialogResult result = MessageBox.Show(
                    this,
                    "警告：您即将关闭「防变砖保护（禁止写入 IDB LBA 34..0x1FFF）」！\r\n\r\n" +
                    "IDB 区域存放设备原厂 DDR 与 Boot1 引导代码。写入错误或不匹配的 IDB 可能导致设备彻底无法启动（仅剩 Maskrom 模式）。\r\n\r\n" +
                    "常规系统刷入与救砖无需关闭此保护。确定要解除 IDB 写入保护吗？",
                    "高危警告 — 确认解除防变砖保护",
                    MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning,
                    MessageBoxDefaultButton.Button2);

                if (result != DialogResult.Yes)
                {
                    _suppressProtectConfirm = true;
                    _chkProtectIdb.Checked = true;
                    _suppressProtectConfirm = false;
                    return;
                }
                AppendLog("警告：用户已手动确认解除 IDB 防变砖保护 (LBA 34..0x1FFF)！");
            }
            else
            {
                AppendLog("已重新开启 IDB 防变砖保护 (LBA 34..0x1FFF)。");
            }

            UpdateSafetyPanelAppearance();
        }

        private void UpdateSafetyPanelAppearance()
        {
            bool protectedMode = _chkProtectIdb.Checked;
            if (protectedMode)
            {
                _cardSafety.BackColor = Palette.Card;
                _cardSafety.CardBorderColor = Palette.CardBorder;
                _cardSafety.AccentStripeColor = Palette.SafeAccent;
                _chkProtectIdb.ForeColor = Palette.SafeAccent;
                _lblProtectWarning.ForeColor = Palette.TextSecondary;
                _lblProtectWarning.Font = _fontHint;
                _lblProtectWarning.Text = "当前已启用硬件边界防变砖保护：任何覆盖 LBA 34..0x1FFF 的写入均会被硬阻止，保护原厂 DDR 与 Boot1。";
                _btnStartFlash.Kind = ButtonKind.Primary;
            }
            else
            {
                _cardSafety.BackColor = Palette.DangerSurface;
                _cardSafety.CardBorderColor = Palette.DangerBorder;
                _cardSafety.AccentStripeColor = Palette.Danger;
                _chkProtectIdb.ForeColor = Palette.Danger;
                _lblProtectWarning.ForeColor = Palette.Danger;
                _lblProtectWarning.Font = _fontBodyBold;
                _lblProtectWarning.Text = "高危状态：已解除 IDB 写入保护！请务必确认目标镜像与 LBA 完全正确，误写 IDB 可能导致变砖。";
                _btnStartFlash.Kind = ButtonKind.Danger;
            }
            _cardSafety.Invalidate();
        }

        private void OnFlashInputModeChanged(object sender, EventArgs e)
        {
            UpdateFlashModeControls();
        }

        private void UpdateFlashModeControls()
        {
            bool singleMode = _radSingleImage.Checked;
            _lblFlashFileCaption.Text = singleMode ? "镜像文件路径：" : "方案文件 (.json)：";
            _lblSingleLbaCaption.Enabled = singleMode;
            _txtSingleLba.Enabled = !_ioBusy && singleMode;
            _lblSingleLbaHint.Enabled = singleMode;
        }

        private void OnDdrSourceChanged(object sender, EventArgs e)
        {
            UpdateDdrSourceControls();
        }

        private void UpdateDdrSourceControls()
        {
            if (_radDdrExternal.Checked)
            {
                UpdateFileHashLabel(_txtCustomDdrPath.Text, _lblDdrHash, "外部 DDR 模式必须选择有效的 0x0471 DDR 文件（如 V2.07），不会静默回退到原厂版。");
            }
            else
            {
                UpdateFileHashLabel(_txtCustomDdrPath.Text, _lblDdrHash, "原厂 V1.29 模式可留空自动查找同目录/最近备份目录的 ddr_stock_v129.bin，也可手动指定。");
            }
        }

        private void OnBrowseFlashPathClick(object sender, EventArgs e)
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                if (_radPlanJson.Checked)
                {
                    dialog.Title = "选择 JSON 分区刷入方案";
                    dialog.Filter = "JSON 刷入方案 (*.json)|*.json|所有文件 (*.*)|*.*";
                }
                else
                {
                    dialog.Title = "选择单个镜像 / idbloader / kloader 文件";
                    dialog.Filter = "固件镜像 (*.img;*.bin)|*.img;*.bin|所有文件 (*.*)|*.*";
                }
                if (dialog.ShowDialog(this) == DialogResult.OK)
                {
                    _txtFlashPath.Text = dialog.FileName;
                }
            }
        }

        private void OnBrowseDdrClick(object sender, EventArgs e)
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                dialog.Title = "选择 RK3308 DDR 初始化文件 (0x0471)";
                dialog.Filter = "DDR 二进制文件 (*.bin)|*.bin|所有文件 (*.*)|*.*";
                if (dialog.ShowDialog(this) == DialogResult.OK)
                {
                    _txtCustomDdrPath.Text = dialog.FileName;
                    UpdateDdrSourceControls();
                }
            }
        }

        private void OnBrowseUsbPlugClick(object sender, EventArgs e)
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                dialog.Title = "选择 RK3308 usbplug 文件 (0x0472)";
                dialog.Filter = "usbplug 二进制文件 (*.bin)|*.bin|所有文件 (*.*)|*.*";
                if (dialog.ShowDialog(this) == DialogResult.OK)
                {
                    _txtUsbPlugPath.Text = dialog.FileName;
                    UpdateFileHashLabel(_txtUsbPlugPath.Text, _lblUsbPlugHash, "留空则自动查找程序同目录的 0x0472 usbplug 文件。");
                }
            }
        }

        private void UpdateFileHashLabel(string path, Label targetLabel, string emptyHint)
        {
            string trimmed = path != null ? path.Trim() : string.Empty;
            if (string.IsNullOrEmpty(trimmed))
            {
                targetLabel.Text = emptyHint;
                targetLabel.ForeColor = Palette.TextSecondary;
                _toolTip.SetToolTip(targetLabel, string.Empty);
                return;
            }
            if (!File.Exists(trimmed))
            {
                targetLabel.Text = "文件不存在：" + trimmed;
                targetLabel.ForeColor = Palette.Danger;
                _toolTip.SetToolTip(targetLabel, string.Empty);
                return;
            }

            try
            {
                FileInfo fi = new FileInfo(trimmed);
                if (fi.Length > 16L * 1024L * 1024L)
                {
                    targetLabel.Text = string.Format(CultureInfo.InvariantCulture, "大小：{0:N0} 字节", fi.Length);
                    targetLabel.ForeColor = Palette.TextSecondary;
                    return;
                }
                string sha = ComputeFileSha256Hex(trimmed);
                targetLabel.Text = string.Format(CultureInfo.InvariantCulture, "已选择 ({0:N0} 字节) · SHA-256: {1}", fi.Length, sha);
                targetLabel.ForeColor = Palette.SafeAccent;
                _toolTip.SetToolTip(targetLabel, sha);
            }
            catch (Exception ex)
            {
                targetLabel.Text = "无法读取文件哈希：" + ex.Message;
                targetLabel.ForeColor = Palette.WarnText;
            }
        }

        private static string ComputeFileSha256Hex(string filePath)
        {
            using (FileStream fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.Read))
            using (SHA256 sha = SHA256.Create())
            {
                byte[] hash = sha.ComputeHash(fs);
                StringBuilder sb = new StringBuilder(hash.Length * 2);
                for (int i = 0; i < hash.Length; i++)
                {
                    sb.Append(hash[i].ToString("x2", CultureInfo.InvariantCulture));
                }
                return sb.ToString();
            }
        }

        private static bool TryParseLba(string text, out ulong lba)
        {
            lba = 0UL;
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }
            string s = text.Trim();
            if (s.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
            {
                return ulong.TryParse(s.Substring(2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out lba);
            }
            return ulong.TryParse(s, NumberStyles.Integer, CultureInfo.InvariantCulture, out lba);
        }

        private void OnStartFlashClick(object sender, EventArgs e)
        {
            if (_ioBusy)
            {
                return;
            }

            string inputPath = _txtFlashPath.Text != null ? _txtFlashPath.Text.Trim() : string.Empty;
            if (string.IsNullOrEmpty(inputPath) || !File.Exists(inputPath))
            {
                MessageBox.Show(this, "请先选择有效的 JSON 方案文件或单个镜像文件。", "提示", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            FlashInputKind inputKind = _radSingleImage.Checked ? FlashInputKind.SingleImageOrKloader : FlashInputKind.PlanJson;
            ulong targetLba = 0UL;
            if (inputKind == FlashInputKind.SingleImageOrKloader)
            {
                if (!TryParseLba(_txtSingleLba.Text, out targetLba))
                {
                    MessageBox.Show(this, "目标起始 LBA 格式无效。请输入十进制数字或 0x 开头的十六进制地址（例如 0x2000）。", "LBA 格式错误", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    _txtSingleLba.Focus();
                    return;
                }
            }

            DdrSourceKind ddrSource = _radDdrExternal.Checked ? DdrSourceKind.ExternalDownloaded : DdrSourceKind.StockExtractedV129;
            string customDdr = _txtCustomDdrPath.Text != null ? _txtCustomDdrPath.Text.Trim() : string.Empty;
            string usbPlug = _txtUsbPlugPath.Text != null ? _txtUsbPlugPath.Text.Trim() : string.Empty;

            if (ddrSource == DdrSourceKind.ExternalDownloaded && (string.IsNullOrEmpty(customDdr) || !File.Exists(customDdr)))
            {
                MessageBox.Show(this, "已选择外部下载 DDR 模式，请先指定存在的外部 DDR 文件。", "缺少外部 DDR 文件", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            bool protectIdb = _chkProtectIdb.Checked;
            string confirmSummary = string.Format(
                CultureInfo.InvariantCulture,
                "即将开始写入设备闪存并执行完整 SHA-256 回读校验：\r\n\r\n" +
                "• 刷入模式：{0}\r\n" +
                "• 目标文件：{1}\r\n" +
                "{2}" +
                "• DDR 来源：{3}\r\n" +
                "• 防变砖保护：{4}\r\n" +
                "• SPL 一致时跳过 IDB：{5}\r\n\r\n" +
                "刷入期间请勿断开 USB 数据线。确认开始？",
                inputKind == FlashInputKind.PlanJson ? "JSON 分区方案" : "单个镜像 / idbloader / kloader",
                inputPath,
                inputKind == FlashInputKind.SingleImageOrKloader
                    ? string.Format(CultureInfo.InvariantCulture, "• 目标 LBA：{0} (0x{0:X})\r\n", targetLba)
                    : string.Empty,
                ddrSource == DdrSourceKind.StockExtractedV129 ? "本机原厂提取 DDR V1.29" : "外部下载 DDR",
                protectIdb ? "已开启（安全，禁止写 IDB）" : "已解除（高危！允许写 IDB）",
                _chkSkipIdbIfSplMatches.Checked ? "是" : "否");

            DialogResult confirm = MessageBox.Show(
                this,
                confirmSummary,
                protectIdb ? "确认开始刷入" : "高危确认 — 解除防变砖保护刷入",
                MessageBoxButtons.YesNo,
                protectIdb ? MessageBoxIcon.Question : MessageBoxIcon.Warning,
                protectIdb ? MessageBoxDefaultButton.Button1 : MessageBoxDefaultButton.Button2);

            if (confirm != DialogResult.Yes)
            {
                return;
            }

            FlashOptions opt = new FlashOptions();
            opt.InputKind = inputKind;
            opt.PlanOrImagePath = inputPath;
            opt.SingleTargetLba = targetLba;
            opt.ProtectIdb = protectIdb;
            opt.SkipIdbIfSplMatches = _chkSkipIdbIfSplMatches.Checked;
            opt.DdrSource = ddrSource;
            opt.CustomDdrPath = customDdr;
            opt.UsbPlugPath = usbPlug;

            UpdateProgressUi(0, "正在初始化并校验固件...", 0.0);
            SetIoBusy(true, "正在刷入固件并校验 SHA-256...");
            AppendLog(string.Format(
                CultureInfo.InvariantCulture,
                "开始刷入 -> 模式={0}, 文件={1}, ProtectIdb={2}, SkipIdbIfSplMatches={3}, DDR={4}",
                opt.InputKind,
                opt.PlanOrImagePath,
                opt.ProtectIdb,
                opt.SkipIdbIfSplMatches,
                opt.DdrSource));

            try
            {
                _host.StartFlash(
                    opt,
                    delegate(int pct, string msg, double speed)
                    {
                        UpdateProgressUi(pct, msg, speed);
                    },
                    delegate(string line)
                    {
                        AppendLog(line);
                    },
                    delegate(bool ok, string summary)
                    {
                        MarshalToUi(delegate
                        {
                            SetIoBusy(false, ok ? "刷入并校验通过" : "刷入失败");
                            if (ok)
                            {
                                UpdateProgressUi(100, "全部写入并 SHA-256 回读校验通过", 0.0);
                                AppendLog("刷入成功：" + NonEmptyOrDash(summary));
                                MessageBox.Show(
                                    this,
                                    string.IsNullOrWhiteSpace(summary)
                                        ? "全部写入并完整 SHA-256 回读校验通过！请拔掉 USB 线并手动开机。"
                                        : summary,
                                    "刷入成功",
                                    MessageBoxButtons.OK,
                                    MessageBoxIcon.Information);
                            }
                            else
                            {
                                AppendLog("刷入失败：" + NonEmptyOrDash(summary));
                                MessageBox.Show(
                                    this,
                                    string.IsNullOrWhiteSpace(summary)
                                        ? "刷入失败，请查看运行日志。请勿直接启动半写入固件，保持 Loader/Maskrom 状态排查后重试。"
                                        : summary,
                                    "刷入失败",
                                    MessageBoxButtons.OK,
                                    MessageBoxIcon.Error);
                            }
                        });
                    });
            }
            catch (Exception ex)
            {
                SetIoBusy(false, "启动刷入失败");
                AppendLog("启动刷入异常：" + ex.Message);
                MessageBox.Show(this, "启动刷入失败：" + ex.Message, "错误", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        // --- Tab 3: ADB Handlers ---

        private void ResolveAdbPathIntoBox(bool logResult)
        {
            try
            {
                string resolved = _host.ResolveDefaultAdbPath();
                if (!string.IsNullOrWhiteSpace(resolved))
                {
                    _txtAdbPath.Text = resolved.Trim();
                    if (logResult)
                    {
                        AppendLog("已定位 adb.exe：" + _txtAdbPath.Text);
                    }
                }
                else if (logResult)
                {
                    AppendLog("未自动找到 adb.exe，请点击「浏览...」手动指定或在下载页获取 platform-tools。");
                }
            }
            catch (Exception ex)
            {
                if (logResult)
                {
                    AppendLog("查找 adb.exe 失败：" + ex.Message);
                }
            }
        }

        private void OnBrowseAdbClick(object sender, EventArgs e)
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                dialog.Title = "选择 adb.exe";
                dialog.Filter = "ADB 可执行文件 (adb.exe)|adb.exe|可执行文件 (*.exe)|*.exe|所有文件 (*.*)|*.*";
                if (dialog.ShowDialog(this) == DialogResult.OK)
                {
                    _txtAdbPath.Text = dialog.FileName;
                }
            }
        }

        private void OnRedetectAdbClick(object sender, EventArgs e)
        {
            ResolveAdbPathIntoBox(true);
        }

        private string GetValidatedAdbPath()
        {
            string path = _txtAdbPath.Text != null ? _txtAdbPath.Text.Trim() : string.Empty;
            if (string.IsNullOrEmpty(path))
            {
                MessageBox.Show(this, "请先指定 adb.exe 路径（或在「驱动与闭源组件下载」页下载 Google platform-tools）。", "未配置 adb.exe", MessageBoxButtons.OK, MessageBoxIcon.Information);
                return null;
            }
            return path;
        }

        private void AppendAdbOutput(string text)
        {
            if (text == null)
            {
                return;
            }
            MarshalToUi(delegate
            {
                if (_txtAdbOutput == null || _txtAdbOutput.IsDisposed)
                {
                    return;
                }
                if (_txtAdbOutput.TextLength > MaxLogCharacters)
                {
                    _txtAdbOutput.Clear();
                }
                _txtAdbOutput.AppendText(text + Environment.NewLine);
                _txtAdbOutput.SelectionStart = _txtAdbOutput.TextLength;
                _txtAdbOutput.ScrollToCaret();
            });
        }

        private void ExecuteAdb(string args, bool saveToLogFile)
        {
            if (_adbBusy)
            {
                return;
            }
            string adbPath = GetValidatedAdbPath();
            if (adbPath == null)
            {
                return;
            }

            SetAdbBusy(true);
            AppendAdbOutput(string.Format(CultureInfo.InvariantCulture, "$ adb {0}", args));
            AppendLog("ADB 执行：adb " + args);

            StringBuilder captured = saveToLogFile ? new StringBuilder() : null;
            try
            {
                _host.RunAdbCommand(
                    adbPath,
                    args,
                    delegate(string line)
                    {
                        if (captured != null && line != null)
                        {
                            lock (captured)
                            {
                                captured.AppendLine(line);
                            }
                        }
                        AppendAdbOutput(line);
                    },
                    delegate(int exitCode)
                    {
                        string savedPath = null;
                        string saveError = null;
                        if (captured != null)
                        {
                            try
                            {
                                string docs = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
                                string logDir = Path.Combine(
                                    string.IsNullOrEmpty(docs) ? AppDomain.CurrentDomain.BaseDirectory : docs,
                                    "E1Flasher",
                                    "adb-logs");
                                Directory.CreateDirectory(logDir);
                                savedPath = Path.Combine(
                                    logDir,
                                    "adb-log-" + DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture) + ".txt");
                                string content;
                                lock (captured)
                                {
                                    content = captured.ToString();
                                }
                                File.WriteAllText(savedPath, content, new UTF8Encoding(false));
                            }
                            catch (Exception ex)
                            {
                                saveError = ex.Message;
                            }
                        }

                        MarshalToUi(delegate
                        {
                            SetAdbBusy(false);
                            AppendAdbOutput(string.Format(CultureInfo.InvariantCulture, "[完成，退出码: {0}]", exitCode));
                            if (!string.IsNullOrEmpty(savedPath))
                            {
                                AppendAdbOutput("[日志已保存至: " + savedPath + "]");
                                AppendLog("ADB 日志已保存：" + savedPath);
                            }
                            else if (!string.IsNullOrEmpty(saveError))
                            {
                                AppendLog("保存 ADB 日志失败：" + saveError);
                            }
                        });
                    });
            }
            catch (Exception ex)
            {
                SetAdbBusy(false);
                AppendAdbOutput("[执行异常] " + ex.Message);
                AppendLog("ADB 执行异常：" + ex.Message);
            }
        }

        private void OnAdbDevicesClick(object sender, EventArgs e)
        {
            ExecuteAdb("devices -l", false);
        }

        private void OnAdbRebootLoaderClick(object sender, EventArgs e)
        {
            DialogResult confirm = MessageBox.Show(
                this,
                "确定要通过 ADB 将设备重启进入 Rockchip Loader 模式吗？",
                "确认重启进 Loader",
                MessageBoxButtons.YesNo,
                MessageBoxIcon.Question);
            if (confirm == DialogResult.Yes)
            {
                ExecuteAdb("reboot loader", false);
            }
        }

        private void OnAdbExportLogClick(object sender, EventArgs e)
        {
            ExecuteAdb("shell \"logcat -d 2>/dev/null || dmesg\"", true);
        }

        private void OnAdbOpenShellClick(object sender, EventArgs e)
        {
            string adbPath = GetValidatedAdbPath();
            if (adbPath == null)
            {
                return;
            }
            try
            {
                AppendLog("正在打开交互式 ADB Shell 窗口...");
                _host.OpenAdbShellWindow(adbPath);
            }
            catch (Exception ex)
            {
                AppendLog("打开 ADB Shell 失败：" + ex.Message);
                MessageBox.Show(this, "打开交互 Shell 失败：" + ex.Message, "错误", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private void OnAdbCommandKeyDown(object sender, KeyEventArgs e)
        {
            if (e.KeyCode == Keys.Enter)
            {
                e.SuppressKeyPress = true;
                RunCustomAdbCommand();
            }
        }

        private void OnAdbRunCustomClick(object sender, EventArgs e)
        {
            RunCustomAdbCommand();
        }

        private void RunCustomAdbCommand()
        {
            string raw = _txtAdbCommand.Text != null ? _txtAdbCommand.Text.Trim() : string.Empty;
            if (string.IsNullOrEmpty(raw))
            {
                return;
            }

            string args;
            if (raw.StartsWith("adb ", StringComparison.OrdinalIgnoreCase))
            {
                args = raw.Substring(4).Trim();
            }
            else if (raw.StartsWith("-s ", StringComparison.OrdinalIgnoreCase) ||
                     raw.StartsWith("shell ", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(raw, "devices", StringComparison.OrdinalIgnoreCase))
            {
                args = raw;
            }
            else
            {
                args = "shell " + raw;
            }

            ExecuteAdb(args, false);
        }

        // --- Tab 4: External URLs ---

        private void OpenExternalUrl(string url, string label)
        {
            try
            {
                AppendLog(string.Format(CultureInfo.InvariantCulture, "在默认浏览器中打开：{0} ({1})", label, url));
                _host.OpenUrl(url);
            }
            catch (Exception ex)
            {
                AppendLog("打开链接失败：" + ex.Message);
                MessageBox.Show(this, "无法打开链接：" + ex.Message, "错误", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }
    }
}
