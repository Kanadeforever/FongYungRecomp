# SPDX-License-Identifier: GPL-3.0-only
"""项目内下载、测速、断点及完整性检查；不改变系统网络设置。"""
from concurrent.futures import ThreadPoolExecutor, as_completed, wait
from pathlib import Path
import gzip
import hashlib
import http.client
import json
import os
import re
import shutil
import socket
import ssl
import tempfile
import time
import urllib.request
import urllib.parse
from urllib.error import HTTPError
import zlib
from html.parser import HTMLParser

UA = 'FongYungRecomp-build/1'
BLOCK = 256 * 1024
SAMPLE_BYTES = 1024 * 1024
SAMPLE_SECONDS = 5
MIN_TRANSFER_RATE = 64 * 1024
TRANSFER_WINDOW = 12

def sha256(path):
    # 大文件分块读取，避免哈希校验本身占用数百 MiB 内存。
    h = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(BLOCK), b''):
            h.update(block)
    return h.hexdigest()

class SecureRedirect(urllib.request.HTTPRedirectHandler):
    # 官方 HTTPS 地址不得重定向到明文 HTTP；本地回归测试仍允许环回 HTTP。
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if req.full_url.startswith('https://') and not newurl.startswith('https://'):
            raise ValueError('拒绝非 HTTPS 重定向')
        return super().redirect_request(req,fp,code,msg,headers,newurl)

OPENER = urllib.request.build_opener(SecureRedirect())

def request(url, headers=None, timeout=20):
    # 生产下载只允许 HTTPS；本地测试服务器可以显式传入 HTTP。
    if urllib.parse.urlsplit(url).scheme not in ('https', 'http'):
        raise ValueError('不支持的下载协议')
    if not url.startswith('https://') and urllib.parse.urlsplit(url).hostname not in ('127.0.0.1', 'localhost'):
        raise ValueError('只允许 HTTPS 下载')
    response = OPENER.open(urllib.request.Request(
        url, headers={'User-Agent': UA, 'Accept-Encoding': 'identity', **(headers or {})}), timeout=timeout)
    if url.startswith('https://') and not response.geturl().startswith('https://'):
        response.close()
        raise ValueError('拒绝降级到非 HTTPS')
    return response

def rank(urls, label=None, rates=None):
    # 并发采样当前文件，使用连接和实际传输时间评分。慢源已收到的部分仍参与排序。
    urls = list(dict.fromkeys(urls))
    def probe(url):
        start = time.monotonic()
        size = 0
        try:
            with request(url, {'Range': f'bytes=0-{SAMPLE_BYTES-1}'}, timeout=4) as src:
                if src.headers.get_content_type() == 'text/html':
                    return 0
                while size < SAMPLE_BYTES and time.monotonic()-start < SAMPLE_SECONDS:
                    data = src.read1(min(BLOCK, SAMPLE_BYTES-size))
                    if not data:
                        break
                    size += len(data)
        except HTTPError as exc:
            exc.close()
        except (OSError, ValueError, http.client.HTTPException):
            pass
        return size / max(0.001, time.monotonic()-start)
    if len(urls) <= 1:
        return urls
    gui = os.environ.get('FY_GUI_PROGRESS') == '1' and label
    if gui:
        print(f'[download] 正在测速：{label}', flush=True)
    pool = ThreadPoolExecutor(max_workers=min(8,len(urls)))
    try:
        tasks = {url: pool.submit(probe, url) for url in urls}
        waves = (len(tasks)+7)//8
        done, _ = wait(tasks.values(), timeout=(SAMPLE_SECONDS+1)*waves)
        scores = {url: task.result() if task in done else 0 for url, task in tasks.items()}
    finally:
        pool.shutdown(wait=False, cancel_futures=True)
    if gui:
        print('[download] ', flush=True)
    if rates is not None:
        rates.update(scores)
    ordered = sorted(urls,key=scores.get,reverse=True)
    summary = '，'.join(f'{urllib.parse.urlsplit(url).hostname} {scores[url]/1024:.0f} KiB/s' for url in ordered)
    print(f'测速：{label or "仓库镜像"}（{summary}）',flush=True)
    return ordered

def candidates(url, mirrors=(), github_proxies=()):
    # 固定提交/标签可直接从 GitHub 自己的 codeload 域取得。
    result = [url]
    match = re.fullmatch(r'https://github\.com/([^/]+/[^/]+)/archive/(.+)\.zip', url)
    if match:
        result.insert(0, 'https://codeload.github.com/'+match[1]+'/zip/'+match[2])
    # 可按顺序配置多个 GitHub 镜像前缀，返回的文件仍由调用方校验。
    result.extend(mirrors)
    if url.startswith(('https://github.com/','https://raw.githubusercontent.com/','https://codeload.github.com/')):
        prefixes = [item.strip().rstrip('/') for item in os.environ.get('FY_GITHUB_MIRROR', '').split(';') if item.strip()]
        if any(not re.match(r'^https://[^/\s]+', prefix) for prefix in prefixes):
            raise ValueError('FY_GITHUB_MIRROR 必须使用 HTTPS 前缀')
        result[:0] = [prefix + '/' + url for prefix in prefixes]
        result.extend(prefix + '/' + url for prefix in github_proxies)
    return result

def import_archive(source, target, verify, decompress=False):
    # 在缓存旁暂存文件，验证通过后才原子替换正式缓存。
    with tempfile.NamedTemporaryFile(prefix=target.name+'.local-', suffix='.part',
                                     dir=target.parent, delete=False) as handle:
        staged = Path(handle.name)
    try:
        if decompress:
            with gzip.open(source, 'rb') as src, staged.open('wb') as dst:
                shutil.copyfileobj(src, dst)
        else:
            shutil.copyfile(source, staged)
        verify(staged)
        staged.replace(target)
    finally:
        staged.unlink(missing_ok=True)

def download(urls, target, verify, attempts=3, bundled=None):
    """verify(path) 成功时正常返回，校验错误时抛异常；只有校验后才替换正式缓存。"""
    target = Path(target)
    target.parent.mkdir(parents=True,exist_ok=True)
    if target.exists():
        try:
            verify(target)
            return target
        except (OSError, ValueError):
            # 保留损坏文件供诊断，而不是让每次重试都卡在同一个坏缓存。
            target.replace(target.with_name(target.name+'.bad-'+str(time.time_ns())))
    if bundled is not None and bundled.is_file():
        # 单文件 gzip 解压后校验原始内容，其他归档保留原来的容器格式。
        try:
            import_archive(bundled, target, verify, bundled.name == target.name+'.gz')
            print(f'已导入随包依赖：{target.name}', flush=True)
            return target
        except (OSError, ValueError, EOFError, zlib.error) as exc:
            print(f'随包依赖不可用，尝试备用来源：{target.name}（{exc}）', flush=True)
    if os.environ.get('FY_PLAYER_BUILD') == '1':
        settings = Path(__file__).resolve().parents[2] / 'work' / 'dependency-paths.json'
        if settings.is_file():
            local = json.loads(settings.read_text(encoding='utf-8')).get(target.name)
            if local:
                print(f'导入本地依赖：{target.name}', flush=True)
                try:
                    import_archive(local, target, verify)
                    return target
                except (OSError, ValueError) as exc:
                    raise ValueError(f'无法导入 {target.name}：{local}。请检查文件或清空此项以自动下载。({exc})') from exc
    errors = []
    gui = os.environ.get('FY_GUI_PROGRESS') == '1'
    rates = {}
    ordered = rank(urls, target.name, rates)
    for index, url in enumerate(ordered):
        later = ordered[index+1:]
        has_fast_next = any(rates.get(other, 0) >= 2*MIN_TRANSFER_RATE for other in later)
        host = urllib.parse.urlsplit(url).hostname
        # 每个地址独立保存残片，避免拼接来自不同源的字节。
        part = target.with_name(target.name+'.'+hashlib.sha256(url.encode()).hexdigest()[:16]+'.part')
        for attempt in range(attempts):
            offset = part.stat().st_size if part.exists() else 0
            too_slow = False
            try:
                print(f'下载：{target.name}（{host}），已有 {offset} 字节，尝试 {attempt+1}/{attempts}',flush=True)
                headers = {'Range':f'bytes={offset}-'} if offset else {}
                with request(url, headers, timeout=8 if later else 20) as src:
                    status = src.status
                    # 只有服务端明确返回正确起点才追加，否则从零开始。
                    if status == 206:
                        m = re.fullmatch(r'bytes (\d+)-(\d+)/(\d+)',src.headers.get('Content-Range',''))
                        if not m or int(m[1])!=offset or int(m[2])+1!=int(m[3]):
                            part.unlink(missing_ok=True)
                            raise OSError('断点响应范围不正确')
                        expected = int(m[3])
                        mode = 'ab' if offset else 'wb'
                    elif status == 200:
                        mode = 'wb'
                        length = src.headers.get('Content-Length')
                        expected = int(length) if length is not None else None
                    else:
                        raise OSError(f'HTTP {status}')
                    received = previous = offset if mode == 'ab' else 0
                    last = window_start = time.monotonic()
                    window_bytes = received
                    try:
                        with part.open(mode) as dst:
                            while True:
                                block = src.read1(BLOCK)
                                if not block:
                                    break
                                dst.write(block)
                                received += len(block)
                                now = time.monotonic()
                                if has_fast_next and now - window_start >= TRANSFER_WINDOW:
                                    too_slow = (received - window_bytes) < MIN_TRANSFER_RATE*(now - window_start)
                                    if too_slow:
                                        raise TimeoutError('实际传输持续低于 64 KiB/s，切换来源')
                                    window_start, window_bytes = now, received
                                if gui and now - last >= 1:
                                    rate = (received - previous) / (now - last) / 1024
                                    print(f'[download] {target.name}：已接收 {received / 1024**2:.1f} MiB，当前 {rate:.0f} KiB/s', flush=True)
                                    last, previous = now, received
                    finally:
                        if gui:
                            print('[download] ', flush=True)
                    if expected is not None and part.stat().st_size != expected:
                        raise OSError('下载长度不完整')
                try:
                    verify(part)
                except (OSError, ValueError):
                    # 长度完整但哈希错误时，旧残片不能再用于续传。
                    part.unlink(missing_ok=True)
                    raise
                part.replace(target)
                return target
            except (OSError, ValueError, EOFError, http.client.HTTPException) as exc:
                # 416 可能是上一次下载完整但未验证；先检查，再决定是否重下。
                if getattr(exc,'code',None)==416 and part.exists():
                    try:
                        verify(part)
                        part.replace(target)
                        return target
                    except (OSError,ValueError):
                        part.unlink(missing_ok=True)
                errors.append(f'{url}: {exc}')
                print(f'下载未完成：{target.name}（{host}）：{exc}',flush=True)
                # 固定的解析失败和证书链错误应交给备用源。临时解析失败和传输中断仍可重试。
                cause = getattr(exc, 'reason', exc)
                if later and (too_slow or isinstance(cause, (TimeoutError, ConnectionResetError, ValueError))):
                    break
                if getattr(exc, 'code', None) in (404, 410) or isinstance(cause, ssl.SSLCertVerificationError) or (
                    isinstance(cause, socket.gaierror) and
                    cause.errno in (socket.EAI_NONAME, getattr(socket, 'EAI_NODATA', 11004), 11004)
                ):
                    break
                if attempt+1<attempts:
                    time.sleep(attempt+1)
    raise OSError('全部下载源失败：'+'；'.join(errors))

def verify_sha(expected):
    def verify(path):
        if sha256(path)!=expected.lower():
            raise ValueError('SHA-256 校验不匹配：'+str(path))
    return verify

class WheelLinks(HTMLParser):
    # PyPI simple 页面只用来发现文件地址，不信任镜像声明的哈希。
    def __init__(self):
        super().__init__()
        self.links=[]
    def handle_starttag(self,tag,attrs):
        if tag=='a':
            href=dict(attrs).get('href')
            if href:
                self.links.append(href)

def wheel_candidates(entry, indexes):
    # 缓存可用或官方文件下载成功时，无需连接镜像索引。
    yield entry['url']
    def discover(index):
        try:
            page=index.rstrip('/')+'/'+entry['project']+'/'
            with request(page,timeout=8) as src:
                parser=WheelLinks()
                parser.feed(src.read(8*1024*1024).decode('utf-8'))
                page=src.geturl()
            for link in parser.links:
                full=urllib.parse.urljoin(page,link)
                if urllib.parse.unquote(urllib.parse.urlsplit(full).path.rsplit('/',1)[-1])==entry['filename'] and full.startswith('https://'):
                    return urllib.parse.urldefrag(full)[0]
        except (OSError,ValueError,http.client.HTTPException):
            pass
        return None
    # 并行查询候选索引。先返回固定文件链接的索引可以立即进入真实下载。
    pool = ThreadPoolExecutor(max_workers=max(1, min(6, len(indexes))))
    try:
        tasks = [pool.submit(discover, index) for index in indexes]
        try:
            for result in as_completed(tasks, timeout=6):
                url = result.result()
                if url:
                    yield url
        except TimeoutError:
            pass
    finally:
        pool.shutdown(wait=False, cancel_futures=True)
