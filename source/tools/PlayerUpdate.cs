// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Web.Script.Serialization;

static class PlayerUpdate
{
    const string ManifestPath = ".build/source/build-kit-manifest.json";
    const string BuilderPath = ".build/source/FongYungBuilder.exe";
    const string LauncherPath = "FongYungBuilder.exe";
    const string PendingPath = "upgrade.pending";
    static readonly string[] Parts = { "docs", "source" };

    sealed class Manifest
    {
        public int format { get; set; }
        public string version { get; set; }
        public Dictionary<string, string> files { get; set; }
    }

    public static void ApplyAvailable(string player)
    {
        var build = Path.Combine(player, ".build");
        var stage = Path.Combine(build, "update-stage");
        Recover(build, stage);
        var update = Path.Combine(player, "update");
        if (!Directory.Exists(update)) return;

        var installed = Path.Combine(player, ManifestPath);
        var version = File.Exists(installed) ? ReadVersion(File.ReadAllText(installed)) : new Version(0, 0, 0);
        string candidate = null;
        string rejected = null;
        foreach (var path in Directory.GetFiles(update, "*.zip")) {
            try {
                using (var archive = ZipFile.OpenRead(path)) {
                    var available = ReadVersion(ReadManifestText(archive));
                    if (available > version) {
                        candidate = path;
                        version = available;
                    }
                }
            } catch (IOException error) {
                rejected = Path.GetFileName(path) + "：" + error.Message;
            } catch (InvalidDataException error) {
                rejected = Path.GetFileName(path) + "：" + error.Message;
            }
        }
        if (candidate == null) {
            if (rejected != null) throw new InvalidDataException(rejected);
            return;
        }
        // 先完整验证 ZIP。备份和目录移动只在已校验的临时目录之外执行。
        Directory.CreateDirectory(stage);
        File.Create(Path.Combine(stage, "owned")).Dispose();
        try {
            var incoming = Path.Combine(stage, "incoming");
            StagePackage(candidate, version, incoming);
            var prepared = Path.Combine(incoming, ".build");
            File.Create(Path.Combine(prepared, "source", PendingPath)).Dispose();

            var previous = Path.Combine(stage, "previous");
            Directory.CreateDirectory(previous);
            foreach (var part in Parts) {
                var current = Path.Combine(build, part);
                if (Directory.Exists(current) && (File.GetAttributes(current) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("无法升级目录链接：" + current);
            }
            var game = Path.Combine(player, "FongYungRecomp.exe");
            if (File.Exists(game) && !File.Exists(Path.Combine(build, "source", PendingPath))) {
                var backup = Path.Combine(build, "update-backup");
                if (Directory.Exists(backup) && (!File.Exists(Path.Combine(backup, "owned")) ||
                    (File.GetAttributes(backup) & FileAttributes.ReparsePoint) != 0))
                    throw new IOException("update-backup 已存在，请移走该目录再升级。");
                File.Copy(game, Path.Combine(previous, "FongYungRecomp.exe"));
                File.Create(Path.Combine(previous, "owned")).Dispose();
            }

            // 先替换文档，最后替换源码。源码移入后，版本清单和升级标记一并生效。
            File.Create(Path.Combine(stage, "installing")).Dispose();
            foreach (var part in Parts) {
                var current = Path.Combine(build, part);
                if (Directory.Exists(current)) Directory.Move(current, Path.Combine(previous, part));
                Directory.Move(Path.Combine(prepared, part), current);
            }
        } catch {
            Recover(build, stage);
            throw;
        }
        Recover(build, stage);
    }

    static void Recover(string build, string stage)
    {
        if (!Directory.Exists(stage)) return;
        if (!File.Exists(Path.Combine(stage, "owned")) || (File.GetAttributes(stage) & FileAttributes.ReparsePoint) != 0)
            throw new IOException("update-stage 不是构建器创建的目录，请移走后重试。");
        if (File.Exists(Path.Combine(stage, "installing"))) {
            var previous = Path.Combine(stage, "previous");
            var incoming = Path.Combine(stage, "incoming", ".build");
            if (!Directory.Exists(Path.Combine(incoming, "source")) && Directory.Exists(Path.Combine(build, "source"))) {
                // 新源码已经就位。只在确实有上一份成功构建时替换唯一备份。
                if (File.Exists(Path.Combine(previous, "owned"))) {
                    var backup = Path.Combine(build, "update-backup");
                    if (Directory.Exists(backup)) Directory.Move(backup, Path.Combine(stage, "older-backup"));
                    Directory.Move(previous, backup);
                }
            } else {
                // 安装中断时先移回临时区中的新版，再还原已移走的旧文件。
                foreach (var part in Parts) {
                    var current = Path.Combine(build, part);
                    var prepared = Path.Combine(incoming, part);
                    var old = Path.Combine(previous, part);
                    if (!Directory.Exists(prepared) && Directory.Exists(current)) Directory.Move(current, prepared);
                    if (Directory.Exists(old)) Directory.Move(old, current);
                }
            }
        }
        Directory.Delete(stage, true);
    }

    static Manifest ParseManifest(string text)
    {
        Manifest manifest;
        try { manifest = new JavaScriptSerializer().Deserialize<Manifest>(text); }
        catch (ArgumentException) { throw new InvalidDataException("发行包清单无法读取。"); }
        catch (InvalidOperationException) { throw new InvalidDataException("发行包清单无法读取。"); }
        Version version;
        if (manifest == null || manifest.format != 1 || !Version.TryParse(manifest.version, out version) ||
            version.Build < 0 || version.Revision >= 0 || manifest.files == null)
            throw new InvalidDataException("发行包清单格式或版本无效。");
        return manifest;
    }

    static Version ReadVersion(string text) { return new Version(ParseManifest(text).version); }

    static string ReadManifestText(ZipArchive archive)
    {
        var entry = archive.GetEntry(ManifestPath);
        if (entry == null || entry.Length > 256 * 1024) throw new InvalidDataException("缺少有效的发行包清单。");
        using (var reader = new StreamReader(entry.Open())) return reader.ReadToEnd();
    }

    static void StagePackage(string path, Version expected, string target)
    {
        using (var archive = ZipFile.OpenRead(path))
        using (var sha = SHA256.Create()) {
            var text = ReadManifestText(archive);
            var manifest = ParseManifest(text);
            if (new Version(manifest.version) != expected) throw new InvalidDataException("升级包的版本已变化。");
            if (!manifest.files.ContainsKey(LauncherPath) || !manifest.files.ContainsKey(BuilderPath) ||
                !manifest.files.ContainsKey(".build/source/build_all.bat") ||
                !manifest.files.ContainsKey(".build/docs/公开构建说明.md"))
                throw new InvalidDataException("升级包缺少构建入口或说明。");

            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            int verified = 0;
            foreach (var entry in archive.Entries) {
                var name = entry.FullName;
                if (!seen.Add(name)) throw new InvalidDataException("升级包包含重复路径：" + name);
                if (name == ManifestPath || ((name == "assets/" || name == "update/") && entry.Length == 0)) continue;
                string hash;
                if (!manifest.files.TryGetValue(name, out hash) || !AllowedPath(name))
                    throw new InvalidDataException("升级包包含不允许的路径：" + name);
                using (var stream = entry.Open()) {
                    var actual = BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "");
                    if (!string.Equals(actual, hash, StringComparison.OrdinalIgnoreCase))
                        throw new InvalidDataException("SHA-256 校验失败：" + name);
                }
                ++verified;
                // 根入口随完整发行包验证，运行中的根入口由首次安装提供。
                if (name == LauncherPath) continue;
                var destination = Path.Combine(target, name.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(destination));
                using (var source = entry.Open())
                using (var output = new FileStream(destination, FileMode.CreateNew)) source.CopyTo(output);
            }
            if (verified != manifest.files.Count) throw new InvalidDataException("升级包文件与清单不一致。");
            File.WriteAllText(Path.Combine(target, ManifestPath), text);
        }
    }

    static bool AllowedPath(string name)
    {
        if (name == LauncherPath) return true;
        if ((!name.StartsWith(".build/source/", StringComparison.Ordinal) &&
             !name.StartsWith(".build/docs/", StringComparison.Ordinal)) ||
            name.Equals(".build/source/" + PendingPath, StringComparison.OrdinalIgnoreCase) ||
            name.Equals(ManifestPath, StringComparison.OrdinalIgnoreCase)) return false;
        foreach (var part in name.Split('/')) {
            if (part.Length == 0 || part.EndsWith(".") || part.EndsWith(" ") ||
                part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0) return false;
            var stem = part.Split('.')[0].TrimEnd(' ').ToUpperInvariant();
            if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
                stem == "CONIN$" || stem == "CONOUT$" ||
                (stem.Length == 4 && (stem.StartsWith("COM") || stem.StartsWith("LPT")) &&
                 "0123456789¹²³".IndexOf(stem[3]) >= 0)) return false;
        }
        return true;
    }
}
