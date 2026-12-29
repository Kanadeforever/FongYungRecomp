// SPDX-License-Identifier: GPL-3.0-only
// Windows 构建入口。选择原版文件后，由现有脚本完成验证、下载和本地编译。
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

sealed class PlayerBuilder : Form
{
    readonly TextBox selected = new TextBox { ReadOnly = true, Dock = DockStyle.Fill };
    readonly Button browse = new Button { Text = "选择 EXE", AutoSize = true };
    readonly Button start = new Button { Text = "开始", AutoSize = true };
    readonly Button play = new Button { Text = "启动游戏", AutoSize = true };
    readonly Button dependencies = new Button { Text = "手动准备依赖", AutoSize = true };
    readonly ProgressBar progress = new ProgressBar { Dock = DockStyle.Fill };
    readonly Label downloadStatus = new Label { Dock = DockStyle.Fill, AutoEllipsis = true, TextAlign = ContentAlignment.MiddleLeft };
    readonly TextBox log = new TextBox {
        Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical,
        Dock = DockStyle.Fill, BackColor = SystemColors.Window
    };
    readonly string source = AppDomain.CurrentDomain.BaseDirectory;
    readonly string player;
    readonly string game;
    readonly string upgradePending;
    bool building;

    PlayerBuilder()
    {
        player = Path.GetFullPath(Path.Combine(source, @"..\.."));
        game = Path.Combine(player, "FongYungRecomp.exe");
        upgradePending = Path.Combine(source, "upgrade.pending");
        Text = "FongYungRecomp构建器";
        Font = SystemFonts.MessageBoxFont;
        ClientSize = new Size(690, 430);
        MinimumSize = new Size(490, 300);
        StartPosition = FormStartPosition.CenterScreen;

        var layout = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 5, Padding = new Padding(12) };
        layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.Absolute, 28));
        layout.RowStyles.Add(new RowStyle(SizeType.Absolute, Font.Height + 6));
        layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.Controls.Add(selected, 0, 0);
        layout.Controls.Add(browse, 1, 0);
        layout.Controls.Add(progress, 0, 1);
        layout.SetColumnSpan(progress, 2);
        layout.Controls.Add(downloadStatus, 0, 2);
        layout.SetColumnSpan(downloadStatus, 2);
        layout.Controls.Add(log, 0, 3);
        layout.SetColumnSpan(log, 2);
        var actions = new FlowLayoutPanel { AutoSize = true, Dock = DockStyle.Fill, FlowDirection = FlowDirection.RightToLeft };
        actions.Controls.Add(start);
        actions.Controls.Add(play);
        actions.Controls.Add(dependencies);
        layout.Controls.Add(actions, 0, 4);
        layout.SetColumnSpan(actions, 2);
        Controls.Add(layout);
        AcceptButton = start;

        var original = Path.Combine(player, @"assets\FongYung.exe");
        var savedInput = Path.Combine(source, @"..\work\input\FongYung.exe");
        if (File.Exists(upgradePending) && File.Exists(savedInput)) selected.Text = Path.GetFullPath(savedInput);
        else if (File.Exists(original)) selected.Text = original;
        browse.Click += delegate {
            using (var dialog = new OpenFileDialog { Title = "选择原版游戏 EXE", Filter = "可执行文件 (*.exe)|*.exe", CheckFileExists = true })
                if (dialog.ShowDialog(this) == DialogResult.OK) selected.Text = dialog.FileName;
            UpdateButtons();
        };
        start.Click += delegate { BeginBuild(); };
        dependencies.Click += delegate {
            try { ShowDependencies(); }
            catch (Exception error) { MessageBox.Show(this, error.Message, "无法打开依赖清单"); }
        };
        play.Click += delegate {
            try { Process.Start(new ProcessStartInfo(game) { WorkingDirectory = player, UseShellExecute = true }); }
            catch (Exception error) { WriteLine(error.Message); }
        };
        FormClosing += delegate(object sender, FormClosingEventArgs args) {
            if (!building) return;
            args.Cancel = true;
            WriteLine("正在构建，请等待本次构建结束。");
        };
        UpdateButtons();
    }

    void UpdateButtons()
    {
        start.Text = File.Exists(upgradePending) ? "升级" : "开始";
        browse.Enabled = !building;
        dependencies.Enabled = !building;
        start.Enabled = !building && File.Exists(selected.Text);
        play.Enabled = !building && File.Exists(game);
    }

    void ShowDependencies()
    {
        // 按构建脚本使用的清单显示直链和文件名。缓存按同名文件查找对应路径。
        var json = new JavaScriptSerializer();
        var upstream = Path.Combine(source, "upstream");
        var tools = json.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(upstream, "toolchain.json")));
        var sources = json.Deserialize<Dictionary<string, Dictionary<string, object>>>(File.ReadAllText(Path.Combine(upstream, "sources.json")));
        var entries = new List<KeyValuePair<string, string>>();
        Action<Dictionary<string, object>, string> add = delegate(Dictionary<string, object> entry, string fallback) {
            object filename;
            entries.Add(new KeyValuePair<string, string>(entry.TryGetValue("filename", out filename) ? (string)filename : fallback, (string)entry["url"]));
        };
        foreach (Dictionary<string, object> entry in (IEnumerable)tools["prebuilt_windows"]) add(entry, null);
        add((Dictionary<string, object>)tools["python"], null);
        foreach (var entry in sources) add(entry.Value, entry.Key + ".zip");
        foreach (Dictionary<string, object> entry in (IEnumerable)tools["wheels"]) {
            var platform = (string)entry["platform"];
            if (platform == "win32" || platform == "any") add(entry, null);
        }

        var settings = Path.Combine(source, @"..\work\dependency-paths.json");
        var saved = File.Exists(settings)
            ? json.Deserialize<Dictionary<string, string>>(File.ReadAllText(settings))
            : new Dictionary<string, string>();
        using (var dialog = new Form {
            Text = "手动准备依赖", Font = Font, ClientSize = new Size(760, 530),
            MinimumSize = new Size(520, 300), StartPosition = FormStartPosition.CenterParent,
            MinimizeBox = false, ShowInTaskbar = false
        }) {
            var layout = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 3, Padding = new Padding(12) };
            layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            layout.Controls.Add(new Label {
                AutoSize = true, Text = "粘贴或选择已下载的文件路径，留空时由构建器自动准备。"
            }, 0, 0);
            var scroll = new Panel { Dock = DockStyle.Fill, AutoScroll = true };
            var rows = new TableLayoutPanel { Dock = DockStyle.Top, AutoSize = true, ColumnCount = 3 };
            rows.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            rows.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            rows.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            scroll.Controls.Add(rows);
            layout.Controls.Add(scroll, 0, 1);
            var paths = new Dictionary<string, TextBox>();
            foreach (var entry in entries) {
                var name = entry.Key;
                var url = entry.Value;
                var row = rows.RowCount;
                rows.RowCount += 2;
                var title = new Label { Text = name, AutoSize = true, Margin = new Padding(3, 8, 3, 0) };
                rows.Controls.Add(title, 0, row);
                rows.SetColumnSpan(title, 3);
                string path;
                var field = new TextBox { Dock = DockStyle.Fill, Text = saved.TryGetValue(name, out path) ? path : "" };
                paths.Add(name, field);
                var open = new Button { Text = "打开下载地址", AutoSize = true };
                var choose = new Button { Text = name.EndsWith(".c") ? "选择文件" : "选择压缩包", AutoSize = true };
                rows.Controls.Add(field, 0, row + 1);
                rows.Controls.Add(open, 1, row + 1);
                rows.Controls.Add(choose, 2, row + 1);
                open.Click += delegate {
                    try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }
                    catch (Exception error) { MessageBox.Show(dialog, error.Message, "无法打开下载地址"); }
                };
                choose.Click += delegate {
                    var pattern = name.EndsWith(".tar.gz") ? "*.tar.gz" : "*" + Path.GetExtension(name);
                    using (var file = new OpenFileDialog {
                        Title = "选择 " + name, Filter = "依赖文件|" + pattern + "|所有文件|*.*",
                        FileName = field.Text, CheckFileExists = true
                    })
                        if (file.ShowDialog(dialog) == DialogResult.OK) field.Text = file.FileName;
                };
            }
            var save = new Button { Text = "保存信息", AutoSize = true, Anchor = AnchorStyles.Right };
            save.Click += delegate {
                try {
                    var selectedPaths = new Dictionary<string, string>();
                    foreach (var field in paths) {
                        var path = field.Value.Text.Trim();
                        if (path.Length == 0) continue;
                        if (!File.Exists(path)) {
                            field.Value.Focus();
                            throw new IOException("文件不存在：" + field.Key + Environment.NewLine + path);
                        }
                        selectedPaths.Add(field.Key, Path.GetFullPath(path));
                    }
                    // 先写临时文件，再替换配置。写入失败时已保存的路径仍然可用。
                    Directory.CreateDirectory(Path.GetDirectoryName(settings));
                    var temporary = settings + "." + Guid.NewGuid().ToString("N") + ".tmp";
                    try {
                        File.WriteAllText(temporary, json.Serialize(selectedPaths));
                        if (File.Exists(settings)) File.Replace(temporary, settings, null);
                        else File.Move(temporary, settings);
                    } finally { File.Delete(temporary); }
                    dialog.Close();
                } catch (Exception error) { MessageBox.Show(dialog, error.Message, "无法保存依赖路径"); }
            };
            layout.Controls.Add(save, 0, 2);
            dialog.Controls.Add(layout);
            dialog.ShowDialog(this);
        }
    }

    void WriteLine(string text)
    {
        log.AppendText(text + Environment.NewLine);
    }

    void OnLine(string text)
    {
        if (text == null) return;
        BeginInvoke(new Action(delegate {
            int value;
            if (text.StartsWith("[download] ", StringComparison.Ordinal)) {
                downloadStatus.Text = text.Substring(11);
            } else if (text.StartsWith("[progress] ", StringComparison.Ordinal) &&
                int.TryParse(text.Substring(11), out value)) {
                progress.Value = Math.Max(progress.Value, Math.Min(100, value));
            } else {
                WriteLine(text);
            }
        }));
    }

    void BeginBuild()
    {
        var input = selected.Text;
        var upgrading = File.Exists(upgradePending);
        building = true;
        progress.Value = 0;
        downloadStatus.Text = "";
        log.Clear();
        UpdateButtons();
        ThreadPool.QueueUserWorkItem(delegate {
            var elapsed = Stopwatch.StartNew();
            int result = -1;
            try {
                var command = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe");
                var info = new ProcessStartInfo(command, "/d /c build_all.bat") {
                    WorkingDirectory = source, UseShellExecute = false, CreateNoWindow = true,
                    RedirectStandardOutput = true, RedirectStandardError = true,
                    StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
                };
                // 文件路径由子进程从环境读取，避免把玩家输入拼到 CMD 命令里。
                info.EnvironmentVariables["FY_SELECTED_GAME_EXE"] = input;
                info.EnvironmentVariables["FY_GUI_PROGRESS"] = "1";
                using (var child = new Process { StartInfo = info }) {
                    child.OutputDataReceived += delegate(object sender, DataReceivedEventArgs args) { OnLine(args.Data); };
                    child.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs args) { OnLine(args.Data); };
                    child.Start();
                    child.BeginOutputReadLine();
                    child.BeginErrorReadLine();
                    child.WaitForExit();
                    result = child.ExitCode;
                }
            } catch (Exception error) { OnLine(error.Message); }
            BeginInvoke(new Action(delegate {
                building = false;
                downloadStatus.Text = "";
                if (result == 0 && File.Exists(game)) {
                    progress.Value = 100;
                    WriteLine((upgrading ? "升级完成：" : "构建完成：") + game);
                } else {
                    WriteLine(File.Exists(game) ? "构建失败，可以继续启动已有程序。" : "构建失败，请检查上方日志。");
                }
                WriteLine("本次耗时：" + elapsed.Elapsed.ToString(@"mm\:ss"));
                UpdateButtons();
            }));
        });
    }

    [STAThread]
    static void Main()
    {
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        // 构建器运行期间锁住当前源码，避免另开根入口时替换正在使用的文件。
        var sessionPath = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, @"..\builder.lock");
        try {
            using (var session = new FileStream(sessionPath, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
            // 窗口使用 EXE 自带的图标，与文件资源管理器显示的图标一致。
            using (var icon = System.Drawing.Icon.ExtractAssociatedIcon(Application.ExecutablePath))
            using (var builder = new PlayerBuilder { Icon = icon })
                Application.Run(builder);
        } catch (IOException error) {
            MessageBox.Show(error.Message, "无法启动 FongYungRecomp 构建器");
        }
    }
}
