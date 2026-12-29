# 只查找这次启动的游戏进程所拥有的可见窗口，避免向其他程序投递消息。
import argparse
import ctypes as c,ctypes.wintypes as w,os,time,subprocess,tempfile
from pathlib import Path

parser=argparse.ArgumentParser(description="验证开场对白，或从本地隔离副本的读档列表进入指定场景")
parser.add_argument("--load-row",type=int,choices=(1,2,3),help="读档列表当前页的行号，从 1 开始")
parser.add_argument("--expect-slot",type=int,help="预期的存档文件编号，从 0 开始")
parser.add_argument("--expect-scene",help="资产索引解析出的 .SB 文件名")
options=parser.parse_args()
if options.load_row is None and (options.expect_slot is not None or options.expect_scene):
    parser.error("读档断言需要指定 --load-row")
if options.load_row is not None and (options.expect_slot is None or not options.expect_scene):
    parser.error("读档验证需要指定预期槽号和场景包名")

u=c.windll.user32
u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
root=Path(__file__).resolve().parents[2]/".local/provided"
log=Path(tempfile.mkdtemp(dir=root/"logs",prefix="desktop-"))
print(log,flush=True)
env={k:v for k,v in os.environ.items() if not k.startswith("FY_")}
if options.load_row is not None:
    env['FY_TRACE_ASSETS']='1'
out=root/"FongYungRecomp.log"
# 游戏会重建日志，先保留上一次运行记录。只允许测试本地副本。
if out.exists():
    out.rename(log/"previous.log")
p=subprocess.Popen([root/"FongYungRecomp.exe"],cwd=root,env=env)
def status():
    if not out.exists():return ""
    with out.open("rb") as f:
        f.seek(max(out.stat().st_size-8192,0));return f.read().decode("utf8","replace")
hwnd=0
@c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
def enum(h,l):
    global hwnd
    pid=w.DWORD();u.GetWindowThreadProcessId(h,c.byref(pid))
    if pid.value==p.pid and u.IsWindowVisible(h):
        hwnd=h;return False
    return True
def size():
    r=w.RECT();u.GetClientRect(hwnd,c.byref(r));return r.right,r.bottom
# 窗口按原版坐标创建。通过客户区和黑边尺寸计算按钮位置，不移动系统鼠标。
def click(x,y):
    width,height=size()
    scale=min(width/640,height/480)
    pos=round(width/2+(x-320)*scale)+(round(height/2+(y-240)*scale)<<16)
    for msg,key in [(512,0),(513,1),(514,0)]:
        # 将移动与按钮消息连续投递，缩短系统真实指针位置覆盖测试坐标的窗口。
        if msg!=512:
            u.PostMessageW(hwnd,512,0,pos)
        if not u.PostMessageW(hwnd,msg,key,pos):
            if p.poll() is not None:
                return
            raise RuntimeError("投递鼠标消息失败")
        if msg!=512:
            time.sleep(.12)

def check_load():
    # 原版列表按存档时间排序，行号与文件槽号分开传入。
    click(480,260)
    time.sleep(1)
    click(247,118+102*(options.load_row-1))
    click(378,395)
    click(357,202)
    expected_slot=f"[资产追踪] 读档槽={options.expect_slot}"
    expected_scene=f"[资产追踪] 场景 {options.expect_scene}".lower()
    deadline=time.monotonic()+45
    while time.monotonic()<deadline and p.poll() is None:
        lines=out.read_text(encoding="utf8",errors="replace").splitlines()
        if expected_slot in lines and expected_scene in {line.lower() for line in lines} and any("[三维统计]" in line for line in lines):
            # 场景请求出现后还需实际绘出 120 帧，再确认窗口正常关闭。
            u.PostMessageW(hwnd,16,0,0)
            p.wait(5)
            if p.returncode or "FATAL" in status():
                raise RuntimeError(f"载入后异常退出，退出码 {p.returncode}")
            print(f"槽位 {options.expect_slot} 已载入 {options.expect_scene}，完成三维绘制并正常退出")
            return
        time.sleep(.2)
    raise RuntimeError(f"读档未达到预期场景或绘制检查点，退出码 {p.returncode}")


try:
    # 菜单与首笔屏幕顶点绘制是两个不同的同步点。普通启动不注入输入。
    for _ in range(200):
        u.EnumWindows(enum,0)
        if hwnd and "Flip 交换链" in status():break
        if p.poll() is not None:raise RuntimeError("进入菜单前退出")
        time.sleep(.1)
    else:raise TimeoutError("菜单未出现")
    time.sleep(1)
    if options.load_row is not None:
        check_load()
        raise SystemExit(0)
    click(480,220)
    clicks=0
    # 以实际经过时间限定测试，避免加载资源的长短改变点击机会。
    deadline=time.monotonic()+150
    while time.monotonic()<deadline:
        if p.poll() is not None:break
        text=out.read_text(encoding="utf8",errors="replace")
        # 进入带点光源的下一场景后停止注入，避免继续点击非对白界面。
        if "[点光源]" in text:
            time.sleep(5)
            break
        if "屏幕顶点" in text:
            click(320,450)
            clicks+=1
        time.sleep(.5)
    if p.poll() is None:
        u.PostMessageW(hwnd,16,0,0)
        p.wait(5)
    # 注入成功不能单独证明剧情推进，另检查音乐切换和运行状态。
    text=out.read_text(encoding="utf8",errors="replace")
    print("对白点击",clicks,"退出码",p.returncode)
    print([line for line in text.splitlines() if "音乐]" in line or "FATAL" in line or "场景状态" in line])
    first=text.find("Track02.ogg")
    second=text.find("Track05.ogg",first+1)
    third=text.find("Track02.ogg",second+1)
    if not clicks or "[点光源]" not in text or p.returncode or "FATAL" in text or not 0<=first<second<third:
        raise SystemExit(1)
finally:
    if p.poll() is None:
        p.terminate()
        p.wait()
    if out.exists(): (log/"boot.log").write_bytes(out.read_bytes())
