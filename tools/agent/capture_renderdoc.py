"""Record real Windows frames through RenderDoc's in-application API and the Agent."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess

from aurora_client import AuroraSession
from verify_demo import DT, SCENARIOS, require


def renderdoc_cmd():
    """Find the installed tool for extracting embedded thumbnails."""
    configured = os.environ.get('RENDERDOC_PATH')
    if configured:
        directory = Path(configured)
        if directory.suffix.lower() == '.dll':
            directory = directory.parent
        yield directory / 'renderdoccmd.exe'
    if os.name == 'nt':
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'SOFTWARE\Khronos\Vulkan\ImplicitLayers') as key:
                for i in range(winreg.QueryInfoKey(key)[1]):
                    path, disabled, _ = winreg.EnumValue(key, i)
                    if Path(path).name.lower() == 'renderdoc.json' and not disabled:
                        yield Path(path).with_name('renderdoccmd.exe')
        except OSError:
            pass
        yield Path(os.environ.get('ProgramFiles', 'C:/Program Files')) / 'RenderDoc/renderdoccmd.exe'
    if command := shutil.which('renderdoccmd'):
        yield Path(command)


def write_json(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n', encoding='utf8')


def record(c, out, args):
    c.pause()
    profile = c.render_profile()['result']
    require(profile['profile'] == args.profile and profile['renderer'] == args.renderer, profile)
    require(c.renderdoc_status()['result']['available'], 'RenderDoc is unavailable')
    write_json(out / 'render_profile.json', profile)
    if args.profile == 'mobile':
        manifest = args.character_sample.resolve().parent / 'mobile/manifest.json'
        data = json.loads(manifest.read_text(encoding='utf8'))
        require(data['content_id'] == profile['content_id'], 'Publication changed after startup')
        write_json(out / 'shader_manifest.json', {name: digest for name, digest in data['files'].items()
                                                 if name.startswith('fbxviewer.vulkan/')})
    view = args.view if args.view is not None else (2 if args.demo == 'night-lighting' else None)
    if view is not None and not args.rebuild:
        c.request('demo.view', {'index': view})
    if args.rebuild:
        c.request('demo.view', {'index': 1})
    if args.warmup:
        c.step(args.warmup, DT)
    c.renderdoc_capture(args.frames, delay=args.delay)
    if args.delay:
        c.step(args.delay, DT)
        pending = c.renderdoc_status()['result']
        require(pending['delay_remaining'] == 0 and not pending['completed'], pending)
    if args.rebuild:
        # Queue the view change only after the last skipped frame. The next
        # actual frame must compute a new light grid; the second can reuse it.
        c.request('demo.view', {'index': 2})
    events = []
    for i in range(args.frames):
        c.step(1, DT)
        rd = c.renderdoc_status()['result']
        require(rd['completed'] == i + 1 and not rd['error'], rd)
        path = Path(rd['captures'][i]).resolve()
        require(path.is_file() and path.stat().st_size and path.suffix == '.rdc', str(path))
        state = c.status()['result']
        stats = c.render_stats(detail='full')['result']
        require(not stats['stale'], 'Expected the frame just presented')
        events.append(dict(frame=state['simulation']['frame_index'], rdc=str(path),
                           size=path.stat().st_size, render_serial=stats['render_serial'],
                           forward_plus=stats['pipeline']['forward_plus']))
        write_json(out / ('render_stats.json' if i == 0 else f'render_stats_{i+1}.json'), stats)
    require(rd['state'] == 'completed' and len(set(rd['captures'])) == args.frames, rd)
    errors = c.logs(min_severity='error')['result']
    report = dict(profile=profile['profile'], host=state['host'], demo=c.request('demo.status')['result'],
                  frames=events, delay=args.delay, warmup=args.warmup, errors=errors)
    write_json(out / 'capture_report.json', report)
    require(not errors['count'], errors)
    return report


def capture(args):
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if (out / 'capture_report.json').exists():
        raise ValueError('Use a new output directory for each capture.')
    previous = os.environ.get('AURORA_RENDERDOC_DIR')
    os.environ['AURORA_RENDERDOC_DIR'] = str(out)
    try:
        session = AuroraSession(args.character_sample, renderer=args.renderer, headless=not args.window,
                                cwd=out, log_dir=out, startup_timeout_s=120,
                                extra_args=['--demo', args.demo, '--render-profile', args.profile, '--renderdoc',
                                            '--width', str(args.width), '--height', str(args.height)])
        try:
            report = record(session.start(), out, args)
        finally:
            # RenderDoc flushes captures and destroys the wrapped device on shutdown.
            session.stop(wait_s=45)
    finally:
        if previous is None:
            os.environ.pop('AURORA_RENDERDOC_DIR', None)
        else:
            os.environ['AURORA_RENDERDOC_DIR'] = previous
    require(session.exit_code == 0, f'Unexpected exit {session.exit_code}. See {out}')
    require('Validation Error' not in ''.join(session.read_output()), f'Vulkan validation error. See {out}')
    cmd = next((p for p in renderdoc_cmd() if p.is_file()), None)
    for i, item in enumerate(report['frames']):
        path = Path(item['rdc'])
        require(path.is_file(), f'Capture removed at shutdown: {path}')
        if cmd:
            preview = out / ('preview.png' if not i else f'preview_{i+1}.png')
            subprocess.run([str(cmd), 'thumb', '-o', str(preview), item['rdc']], check=True)
            item['preview'] = str(preview)
        print(item['rdc'])
    write_json(out / 'capture_report.json', report)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--character-sample', required=True, type=Path)
    p.add_argument('--out-dir', type=Path, required=True)
    p.add_argument('--renderer', choices=('vulkan', 'dx11'), default='vulkan')
    p.add_argument('--profile', choices=('desktop', 'mobile'), default='mobile')
    p.add_argument('--demo', choices=SCENARIOS, default='night-lighting')
    p.add_argument('--view', type=int)
    p.add_argument('--width', type=int, default=2280)
    p.add_argument('--height', type=int, default=1080)
    p.add_argument('--frames', type=int, default=1)
    p.add_argument('--delay', type=int, default=0)
    p.add_argument('--warmup', type=int, default=12)
    p.add_argument('--window', action='store_true')
    p.add_argument('--rebuild', action='store_true', help='Switch night-lighting from camera 1 to 2 for the first capture')
    args = p.parse_args()
    if args.renderer != 'vulkan' and args.profile == 'mobile':
        p.error('Mobile Preview requires Vulkan')
    if not (1 <= args.frames <= 16 and 0 <= args.warmup <= 600 and 0 <= args.delay <= 600):
        p.error('Expected 1-16 captures and 0-600 warmup/delay frames')
    if args.rebuild and (args.demo != 'night-lighting' or args.view not in (None, 2)):
        p.error('--rebuild requires night-lighting view 2')
    capture(args)


if __name__ == '__main__':
    main()
