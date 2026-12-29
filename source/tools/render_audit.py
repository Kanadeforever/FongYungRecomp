# SPDX-License-Identifier: GPL-3.0-only
"""统计真实 Guest 三维绘制及状态；不把 HLE 日志当成原版 Direct3D 像素对照。"""
import argparse
import collections
import json
from pathlib import Path
import re

def audit(lines):
    # 每个状态写入持续有效，直到下一次写入。未知状态保留 None，不猜测默认值。
    keys=(7,14,15,19,20,22,23,27,28,29,41,48)
    rs={}
    counts=collections.Counter()
    fvf=collections.Counter()
    callers=collections.Counter()
    pending=None
    for line in lines:
        m=re.search(r'\[RenderState\] (\d+)=([0-9A-Fa-f]+)',line)
        if m:
            rs[int(m[1])]=int(m[2],16)
        m=re.search(r'\[DrawIndexedPrimitive\] caller=(\w+) prim=(\d+) FVF=(\w+) vertices=(\d+) indices=(\d+) flags=(\w+) texture0=(-?\d+)',line)
        if m:
            # 只在对应提交日志出现后计数，排除超时中断的末笔请求。
            pending=(m[1],m[3],tuple(rs.get(i) for i in keys))
        if '[三维 GPU]' in line and pending:
            caller,layout,states=pending
            pending=None
            callers[caller]+=1
            fvf[layout]+=1
            counts[states]+=1
    return {'submitted_with_matching_request':sum(fvf.values()),'fvf':dict(fvf),
            'callers':dict(callers),'render_state_keys':list(keys),
            'render_state_counts':[{'values':list(k),'draws':v} for k,v in counts.most_common()],
            'note':'只统计已记录的 Guest HLE 状态；null 表示此前没有观测到该状态的设置，不等于0；并非原版 Direct3D 像素差分。'}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('log',type=Path)
    p.add_argument('--output',type=Path)
    args=p.parse_args()
    with args.log.open(encoding='utf-8',errors='replace') as stream:
        result=audit(stream)
    text=json.dumps(result,ensure_ascii=False,indent=2)
    if args.output:
        args.output.write_text(text+'\n',encoding='utf-8')
    else:
        print(text)

if __name__=='__main__':
    main()
