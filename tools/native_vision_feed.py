#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 maninblack
# SPDX-License-Identifier: MIT
"""Native-only read feed over the existing private same-UID assignment socket.

No mutation, VISS/TLS credential, browser endpoint, model or image persistence.
"""
import argparse
import json
import math
import os
from pathlib import Path
import signal
import select
import socket
import stat
import sys
import time
from uuid import UUID,uuid4

MAX_RESPONSE=2097152
WRITE_BUDGET=.1
STOP=False
FAILURES=frozenset(('REQUEST','WRITE_DEADLINE','PIPE_CLOSED','STOP_DURING_WRITE','IO','INTERNAL'))


def failure(stage,number=0):
    # One bounded fixed diagnostic on an existing terminal path. No values,
    # paths, source identities, packet contents or exception strings.
    if stage not in FAILURES:stage='INTERNAL'
    number=number if type(number) is int and 0<=number<=4095 else 0
    try:print('VISION_FEED_FAILURE '+stage+' errno='+str(number),file=sys.stderr,flush=True)
    except OSError:pass
    return 1


def transfer_failure(stage,phase,total,pending,writes,wait_us,write_us,began):
    # Only terminal numeric transfer metadata; never packet content/identity.
    def bounded(value):return max(0,min(1000000000,int(value)))
    phase=phase if phase in ('CHECK','WAIT','WRITE') else 'CHECK'
    values=[total-len(pending),total,writes,wait_us,write_us,(time.monotonic()-began)*1000000]
    try:print('VISION_FEED_TRANSFER phase='+phase+' '+ ' '.join(k+'='+str(bounded(v)) for k,v in zip(
        ('sent','total','writes','waitUs','writeUs','elapsedUs'),values)),file=sys.stderr,flush=True)
    except OSError:pass
    return failure(stage)


def require(ok):
    if not ok:raise ValueError('VISION_NATIVE_FEED_INVALID')


def unique(pairs):
    value={}
    for key,item in pairs:require(key not in value);value[key]=item
    return value


def unavailable(source,reason='UNAVAILABLE'):
    return dict(schemaVersion=1,kind='native-vision-display',sourceId=source,state='UNAVAILABLE',reason=reason,
        captureAgeMs=None,frame=None,image=None,visualization=None,serviceVersions=None)


def read(path,source,clock=time.monotonic):
    require(str(UUID(source))==source)
    parent=path.parent.stat();info=path.lstat()
    require(stat.S_ISDIR(parent.st_mode) and parent.st_uid==os.getuid() and parent.st_mode&0o077==0)
    require(stat.S_ISSOCK(info.st_mode) and info.st_uid==os.getuid() and info.st_mode&0o077==0 and not path.is_symlink())
    request=dict(schemaVersion=1,action='vision-display',requestId=str(uuid4()));began=clock();end=began+2
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(max(.001,end-clock()));connection.connect(str(path));connection.sendall((json.dumps(request)+'\n').encode())
        pending=bytearray()
        while not pending.endswith(b'\n'):
            require(clock()<end and len(pending)<MAX_RESPONSE);connection.settimeout(max(.001,end-clock()))
            block=connection.recv(min(65536,MAX_RESPONSE-len(pending)));require(bool(block));pending.extend(block)
        require(pending.count(b'\n')==1 and len(pending)<=MAX_RESPONSE)
    value=json.loads(pending,object_pairs_hook=unique,parse_constant=lambda _:(_ for _ in ()).throw(ValueError('NUMBER_INVALID')))
    require(type(value) is dict and set(value)=={'schemaVersion','requestId','result','display'}
        and type(value['schemaVersion']) is int and value['schemaVersion']==1 and value['requestId']==request['requestId'] and value['result']=='ACCEPTED')
    display=value['display'];require(type(display) is dict and display.get('sourceId')==source
        and set(display)==set(unavailable(source)) and display.get('kind')=='native-vision-display'
        and type(display.get('schemaVersion')) is int and display['schemaVersion']==1)
    if display.get('captureAgeMs') is not None:
        age=display['captureAgeMs'];require(type(age) in (int,float) and math.isfinite(age) and 0<=age<=1000)
        # Conservatively include the whole read RTT; never refresh capture age.
        display['captureAgeMs']=age+(clock()-began)*1000
        if display['captureAgeMs']>1000:return unavailable(source,'RESULT_STALE')
    return display


def main():
    global STOP
    parser=argparse.ArgumentParser();parser.add_argument('--socket',type=Path,required=True);parser.add_argument('--source-id',required=True);parser.add_argument('--pull',action='store_true');a=parser.parse_args()
    require(a.socket.is_absolute() and str(UUID(a.source_id))==a.source_id)
    os.set_blocking(sys.stdout.fileno(),False)
    def stop(*_):
        global STOP
        STOP=True
    for number in (signal.SIGTERM,signal.SIGINT):signal.signal(number,stop)
    while not STOP:
        if a.pull:
            request=sys.stdin.buffer.readline(6)
            if request!=b'next\n':return 0 if request==b'' else failure('REQUEST')
        began=time.monotonic()
        try:value=read(a.socket,a.source_id)
        except (OSError,ValueError,TypeError,KeyError):value=unavailable(a.source_id)
        # A blocked consumer must not replay old pictures as fresh. Include
        # the whole bounded write allowance in age, or close the feed.
        if value['captureAgeMs'] is not None:
            value['captureAgeMs']+=WRITE_BUDGET*1000
            if value['captureAgeMs']>1000:value=unavailable(a.source_id,'RESULT_STALE')
        pending=memoryview((json.dumps(value,separators=(',',':'),allow_nan=False)+'\n').encode())
        write_began=time.monotonic();end=write_began+WRITE_BUDGET
        total=len(pending);writes=wait_us=write_us=0;phase='CHECK'
        while pending:
            remaining=end-time.monotonic()
            if STOP or remaining<=0:return transfer_failure('STOP_DURING_WRITE' if STOP else 'WRITE_DEADLINE',phase,total,pending,writes,wait_us,write_us,write_began)
            before=time.monotonic();phase='WAIT'
            _,writable,_=select.select([],[sys.stdout],[],remaining)
            wait_us=max(wait_us,(time.monotonic()-before)*1000000)
            if not writable:return transfer_failure('WRITE_DEADLINE',phase,total,pending,writes,wait_us,write_us,write_began)
            before=time.monotonic();phase='WRITE'
            try:
                pending=pending[os.write(sys.stdout.fileno(),pending):];writes+=1
                write_us=max(write_us,(time.monotonic()-before)*1000000)
            except BlockingIOError:continue
            except BrokenPipeError:return failure('PIPE_CLOSED')
        time.sleep(max(0,.2-(time.monotonic()-began)))
    return 0


def entry():
    try:return main()
    except OSError as error:return failure('IO',error.errno)
    except Exception:return failure('INTERNAL')


if __name__=='__main__':raise SystemExit(entry())
