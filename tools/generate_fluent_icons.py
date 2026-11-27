"""Regenerate the committed Direct2D icon paths. Requires fonttools."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import quote
from urllib.request import Request, urlopen
from xml.etree import ElementTree

from fontTools.pens.recordingPen import RecordingPen
from fontTools.svgLib.path import parse_path

ROOT = Path(__file__).resolve().parents[1]
REVISION = 'a3de63245b4fa49c30e20d9838593a105affe774'
UPSTREAM = f'https://raw.githubusercontent.com/microsoft/fluentui-system-icons/{REVISION}'
ICONS = {
    'sidebar': 'Panel Left', 'sidebar_hide': 'Panel Left Contract', 'back': 'Arrow Left',
    'forward': 'Arrow Right', 'reload': 'Arrow Clockwise', 'dismiss': 'Dismiss',
    'add': 'Add', 'menu': 'More Horizontal', 'star': 'Star', 'star_filled': 'Star:filled',
    'globe': 'Globe', 'secure': 'Lock Closed', 'performance': 'Gauge', 'gaming': 'Games',
    'search': 'Search', 'up': 'Chevron Up', 'down': 'Chevron Down', 'pin': 'Pin',
    'remove': 'Delete', 'tab': 'Tab', 'history': 'History', 'downloads': 'Arrow Download',
    'settings': 'Settings', 'private_view': 'Eye Off', 'sleep': 'Pause', 'check': 'Checkmark',
    'horizontal': 'Window', 'bookmarks': 'Book Star', 'system_theme': 'Laptop',
    'return_key': 'Arrow Enter Left', 'all_tabs': 'Navigation',
}


def fetch(relative):
    request = Request(f'{UPSTREAM}/{quote(relative)}', headers={'User-Agent': 'Still-Fluent-Icon-Generator'})
    for attempt in range(3):
        try:
            with urlopen(request, timeout=15) as response:
                return response.read()
        except HTTPError as e:
            if e.code < 500 or attempt == 2:
                raise


def icon(spec):
    name, _, variant = spec.partition(':')
    variant = variant or 'regular'
    stem = name.lower().replace(' ', '_')
    for size in (20, 24, 16):
        try:
            svg = ElementTree.fromstring(fetch(f'assets/{name}/SVG/ic_fluent_{stem}_{size}_{variant}.svg'))
            break
        except HTTPError as e:
            if e.code != 404:
                raise
    else:
        raise RuntimeError(f'Official icon not found: {spec}')
    x, y, w, h = map(float, svg.attrib['viewBox'].split())
    pen = RecordingPen()
    for path in svg:
        assert path.tag.endswith('}path') and 'transform' not in path.attrib
        parse_path(path.attrib['d'], pen)
    ops = {'moveTo': 'move', 'lineTo': 'line', 'curveTo': 'curve', 'qCurveTo': 'quad',
           'closePath': 'close', 'endPath': 'close'}
    body = []
    for action, points in pen.value:
        coords = ', '.join(f'{v:.6f}f' for px, py in points for v in ((px - x) / w, (py - y) / h))
        body.append(f'    {{PathOp::{ops[action]}' + (f', {{{coords}}}' if coords else ', {}') + '},')
    return '\n'.join(body)


def main():
    with ThreadPoolExecutor(max_workers=4) as pool:
        paths = list(pool.map(icon, ICONS.values()))
    out = [f'// Generated from Microsoft Fluent System Icons ({REVISION}).',
           '// SPDX-License-Identifier: MIT', '#pragma once', '#include <array>', '#include <span>',
           'namespace still::design {',
           'enum class Icon { ' + ', '.join(ICONS) + ', count };',
           'enum class PathOp { move, line, curve, quad, close };',
           'struct PathCommand { PathOp op; std::array<float, 6> points; };']
    for name, path in zip(ICONS, paths, strict=True):
        out.extend([f'inline constexpr PathCommand path_{name}[]{{', path, '};'])
    out.append('inline constexpr std::span<const PathCommand> icon_paths[]{')
    out.extend(f'    path_{name},' for name in ICONS)
    out.extend(['};', '} // namespace still::design', ''])
    (ROOT / 'src/fluent_icons.hpp').write_text('\n'.join(out), encoding='utf-8')
    license_path = ROOT / 'licenses/Fluent System Icons/MIT.txt'
    license_path.parent.mkdir(exist_ok=True, parents=True)
    license_path.write_bytes(fetch('LICENSE'))
    print(f'Wrote {len(paths)} Fluent icon paths from {REVISION}.')


if __name__ == '__main__':
    main()
