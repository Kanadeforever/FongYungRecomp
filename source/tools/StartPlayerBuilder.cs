// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Diagnostics;
using System.IO;
using System.Windows.Forms;

static class StartPlayerBuilder
{
    [STAThread]
    static void Main()
    {
        // 以启动器所在目录定位安装文件。等待升级完成再启动实际构建器。
        var player = AppDomain.CurrentDomain.BaseDirectory;
        var build = Path.Combine(player, ".build");
        try {
            Directory.CreateDirectory(build);
            using (var session = new FileStream(Path.Combine(build, "builder.lock"), FileMode.OpenOrCreate,
                                                FileAccess.ReadWrite, FileShare.None)) {
                try { PlayerUpdate.ApplyAvailable(player); }
                catch (Exception error) { MessageBox.Show(error.Message, "无法应用升级包"); }
            }
            Process.Start(Path.Combine(build, @"source\FongYungBuilder.exe"));
        } catch (Exception error) {
            MessageBox.Show(error.Message, "无法启动 FongYungRecomp 构建器");
        }
    }
}
