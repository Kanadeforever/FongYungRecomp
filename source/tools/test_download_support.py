# SPDX-License-Identifier: GPL-3.0-only
"""不依赖外部网络或原版游戏的下载及资源调度回归。"""
import gzip
import hashlib
import http.server
from pathlib import Path
import socket
import ssl
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from urllib.error import URLError

import download_support as dl
from build_resources import auto_jobs
from msys_mirrors import configure

PAYLOAD = bytes(range(256))*4096

class Fixture(http.server.BaseHTTPRequestHandler):
    # 提供完整响应、截断响应及 Range 响应，真实触发客户端下载逻辑。
    def log_message(self,*args):
        pass
    def do_GET(self):
        requested=self.headers.get('Range')
        self.server.calls.append((self.path,requested))
        if self.path=='/offline':
            self.send_error(503)
            return
        if self.path=='/bad':
            content=b'wrong'
            self.send_response(200)
        elif requested:
            begin, stop = requested.removeprefix('bytes=').split('-',1)
            start=int(begin)
            end=min(int(stop),len(PAYLOAD)-1) if stop else len(PAYLOAD)-1
            content=PAYLOAD[start:end+1]
            self.send_response(206)
            self.send_header('Content-Range',f'bytes {start}-{end}/{len(PAYLOAD)}')
        else:
            content=PAYLOAD
            self.send_response(200)
        self.send_header('Content-Length',str(len(content)))
        self.end_headers()
        if self.path=='/resume' and not requested:
            # 故意在传输一半时中断，下一次连接必须带正确 Range。
            self.wfile.write(content[:524288])
            self.wfile.flush()
            self.connection.shutdown(socket.SHUT_RDWR)
        elif self.path=='/slow':
            # 模拟约 40 KiB/s 的来源，客户端下载应选择快速镜像。
            try:
                for i in range(0,len(content),4096):
                    self.wfile.write(content[i:i+4096])
                    self.wfile.flush()
                    time.sleep(.1)
            except ConnectionError:
                pass
        else:
            self.wfile.write(content)

class DownloadTests(unittest.TestCase):
    def setUp(self):
        self.server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Fixture)
        self.server.calls=[]
        self.thread=threading.Thread(target=self.server.serve_forever,daemon=True)
        self.thread.start()
        self.base=f'http://127.0.0.1:{self.server.server_port}'
        self.temp=tempfile.TemporaryDirectory()
        self.target=Path(self.temp.name)/'file.bin'
        self.verify=dl.verify_sha(hashlib.sha256(PAYLOAD).hexdigest())
    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
        self.temp.cleanup()
    def test_resume_cache(self):
        dl.download([self.base+'/resume'],self.target,self.verify,attempts=2)
        self.assertEqual(self.target.read_bytes(),PAYLOAD)
        self.assertIn(('/resume','bytes=524288-'),self.server.calls)
        before=len(self.server.calls)
        dl.download([self.base+'/offline'],self.target,self.verify,attempts=1)
        self.assertEqual(before,len(self.server.calls))
    def test_rank(self):
        result=dl.rank([self.base+'/offline',self.base+'/ok'])
        self.assertEqual(result[0],self.base+'/ok')
    def test_download_prefers_fast_mirror(self):
        with patch.object(dl, 'SAMPLE_BYTES', 128*1024), patch.object(dl, 'SAMPLE_SECONDS', 1):
            dl.download([self.base+'/slow',self.base+'/offline',self.base+'/ok'],self.target,self.verify)
        self.assertEqual({path for path, requested in self.server.calls if requested}, {'/slow','/offline','/ok'})
        self.assertEqual([path for path, requested in self.server.calls if not requested], ['/ok'])
        self.assertEqual(self.target.read_bytes(),PAYLOAD)
    def test_actual_transfer_switches_after_slowdown(self):
        urls = [self.base+'/slow',self.base+'/ok']
        def rank(candidates, label, rates):
            rates.update({url: 1024*1024 for url in candidates})
            return candidates
        with patch.object(dl, 'rank', side_effect=rank), patch.object(dl, 'TRANSFER_WINDOW', 1):
            dl.download(urls,self.target,self.verify)
        self.assertEqual(self.server.calls,[('/slow',None),('/ok',None)])
        self.assertEqual(self.target.read_bytes(),PAYLOAD)
        self.assertTrue(any(p.stat().st_size for p in self.target.parent.glob('*.part')))
    def test_fallback(self):
        self.target.write_bytes(b'bad cache')
        with patch.object(dl,'rank',side_effect=lambda urls,*_: urls):
            dl.download([self.base+'/bad',self.base+'/ok'],self.target,self.verify,attempts=1)
        self.assertEqual(self.server.calls,[('/bad',None),('/ok',None)])
        self.assertEqual(self.target.read_bytes(),PAYLOAD)
        self.assertEqual(len(list(self.target.parent.glob('*.bad-*'))),1)
    def test_reject(self):
        with self.assertRaises(OSError):
            dl.download([self.base+'/bad'],self.target,self.verify,attempts=1)
        self.assertFalse(self.target.exists())
    def test_bundled_gzip(self):
        bundled = self.target.with_name(self.target.name+'.gz')
        bundled.write_bytes(gzip.compress(PAYLOAD))
        dl.download([self.base+'/offline'], self.target, self.verify, bundled=bundled)
        self.assertEqual(self.target.read_bytes(), PAYLOAD)
        self.assertEqual(self.server.calls, [])
    def test_bad_bundle_uses_download(self):
        bundled = self.target.with_name(self.target.name+'.gz')
        bundled.write_bytes(b'invalid gzip')
        dl.download([self.base+'/ok'], self.target, self.verify, bundled=bundled)
        self.assertEqual(self.target.read_bytes(), PAYLOAD)
        self.assertEqual(self.server.calls, [('/ok', None)])
    def test_dns_and_certificate_errors_switch_sources(self):
        real_request = dl.request
        urls = ['https://dns.example/file', 'https://certificate.example/file', self.base+'/ok']
        calls = []
        def request(url, *args, **kwargs):
            calls.append(url)
            if url == urls[0]:
                raise URLError(socket.gaierror(11004, 'getaddrinfo failed'))
            if url == urls[1]:
                raise URLError(ssl.SSLCertVerificationError('unable to get local issuer certificate'))
            return real_request(url, *args, **kwargs)
        with patch.object(dl, 'request', side_effect=request), patch.object(dl,'rank',side_effect=lambda urls,*_: urls):
            dl.download(urls, self.target, self.verify)
        self.assertEqual(calls, urls)
    def test_configured_mirrors_keep_order(self):
        url = 'https://github.com/project/repo/archive/pinned.zip'
        with patch.dict('os.environ', {'FY_GITHUB_MIRROR': 'https://one.example/; https://two.example/'}):
            self.assertEqual(dl.candidates(url, ['https://mirror.example/source.zip'], ['https://proxy.example']), [
                'https://one.example/' + url, 'https://two.example/' + url,
                'https://codeload.github.com/project/repo/zip/pinned', url,
                'https://mirror.example/source.zip', 'https://proxy.example/' + url,
            ])
    def test_resources(self):
        gib=1024**3
        self.assertEqual(auto_jobs(32,64*gib),8)
        self.assertEqual(auto_jobs(16,5*gib),2)
        self.assertEqual(auto_jobs(4,gib),1)
    def test_mirror_config(self):
        msys=Path(self.temp.name)/'msys64'
        directory=msys/'etc/pacman.d'
        directory.mkdir(parents=True)
        conf=msys/'etc/pacman.conf'
        conf.write_text('[options]\nSigLevel = Required\n#ParallelDownloads = 5\n')
        for name in ('mingw','msys'):
            (directory/('mirrorlist.'+name)).write_text('original\n')
        with patch('msys_mirrors.rank',side_effect=lambda urls:list(reversed(urls))):
            configure(msys,{'msys2_repositories':['https://a.example','https://b.example']})
        self.assertIn('SigLevel = Required',conf.read_text())
        self.assertIn('ParallelDownloads = 5',conf.read_text())
        self.assertIn('https://b.example/mingw/$repo/',(directory/'mirrorlist.mingw').read_text().splitlines()[1])
        self.assertIn('https://b.example/msys/$arch/',(directory/'mirrorlist.msys').read_text().splitlines()[1])
        self.assertEqual((directory/'mirrorlist.mingw.fy-original').read_text(),'original\n')

if __name__=='__main__':
    unittest.main(verbosity=2)
