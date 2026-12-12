#!/usr/bin/env python3
"""Reproduce the PCB inventory, netlist, summary and routing overview from supplied CAD."""
import argparse
from collections import Counter
import csv
import hashlib
import html
import io
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parent.parent / 'hardware/main-board'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def csv_data(rows):
    out = io.StringIO(newline='')
    writer = csv.writer(out, lineterminator='\n')
    for row in rows:
        writer.writerow(["'" + v if isinstance(v, str) and v.startswith(('=', '+', '-', '@')) else v for v in row])
    return out.getvalue()


def assets():
    archive_path = ROOT / 'source/SD Rev Main Board.fbrd'
    source = (ROOT / 'source/Sentry-Main-Board.brd').read_bytes()
    with zipfile.ZipFile(archive_path) as archive:
        member = next(n for n in archive.namelist() if n.lower().endswith('.brd'))
        if archive.read(member) != source:
            raise ValueError('The extracted board differs from the original archive.')
        preview = archive.read(next(n for n in archive.namelist() if n.endswith('/Previews/small.png')))
    document = ET.fromstring(source)
    board = document.find('./drawing/board')
    if board is None:
        raise ValueError('No EAGLE board found.')
    elements = {e.get('name'): e for e in board.findall('./elements/element')}
    packages = {(lib.get('name'), package.get('name')): package
                for lib in board.findall('./libraries/library') for package in lib.findall('./packages/package')}
    signals = board.findall('./signals/signal')
    connections = [['signal', 'component', 'pad']]
    for signal in signals:
        for ref in signal.findall('contactref'):
            element = elements.get(ref.get('element'))
            if element is None:
                raise ValueError('Net references an unknown component.')
            package = packages[(element.get('library'), element.get('package'))]
            pads = {p.get('name') for p in package if p.tag in ('pad', 'smd')}
            if ref.get('pad') not in pads:
                raise ValueError('Net references an unknown footprint pad: ' + str(ref.attrib))
            connections.append([signal.get('name'), ref.get('element'), ref.get('pad')])
    inventory = [['reference', 'value_as_designed', 'footprint', 'library', 'manufacturer', 'x_mm', 'y_mm', 'rotation']]
    for name, element in sorted(elements.items()):
        attrs = {a.get('name'): a.get('value') for a in element.findall('attribute')}
        inventory.append([name, element.get('value', ''), element.get('package'), element.get('library'),
                          attrs.get('MANUFACTURER_NAME', ''), element.get('x'), element.get('y'), element.get('rot', 'R0')])
    outline = [w for w in board.findall('./plain/wire') if w.get('layer') == '20']
    xs = [float(w.get(k)) for w in outline for k in ('x1', 'x2')]
    ys = [float(w.get(k)) for w in outline for k in ('y1', 'y2')]
    bounds = min(xs), min(ys), max(xs), max(ys)
    layers = {n.get('number'): n.get('name') for n in document.findall('./drawing/layers/layer')}
    route_layers = Counter(w.get('layer') for s in signals for w in s.findall('wire'))
    summary = {
        'source_archive': archive_path.name, 'archive_sha256': digest(archive_path.read_bytes()),
        'board_file': 'Sentry-Main-Board.brd', 'board_sha256': digest(source),
        'eagle_version': document.get('version'), 'placed_components': len(elements),
        'signals': len(signals), 'contact_references': len(connections) - 1,
        'routed_segments': sum(route_layers.values()),
        'routes_by_layer': {layers[k]: n for k, n in sorted(route_layers.items())},
        'vias': sum(len(s.findall('via')) for s in signals),
        'copper_pour_objects': sum(len(s.findall('polygonpour')) for s in signals),
        'outline_width_mm': round(bounds[2] - bounds[0], 3),
        'outline_height_mm': round(bounds[3] - bounds[1], 3),
        'status': 'Supplied board revision; no new DRC/ERC, schematic review or fabrication verification performed.',
    }
    return {
        'exports/board-summary.json': json.dumps(summary, indent=2) + '\n',
        'exports/component-inventory.csv': csv_data(inventory),
        'exports/net-connections.csv': csv_data(connections),
        'images/routing-overview.svg': render(board, elements, packages, bounds, summary),
        'images/fusion-preview.png': preview,
        'SHA256SUMS': digest(archive_path.read_bytes()) + '  source/' + archive_path.name + '\n' + digest(source) + '  source/Sentry-Main-Board.brd\n',
    }


def render(board, elements, packages, bounds, summary):
    x0, y0, x1, y1 = bounds
    scale = min(1024 / (x1 - x0), 866 / (y1 - y0))
    esc = html.escape
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1200 1150" role="img" aria-labelledby="title desc">',
             '<title id="title">SENTRY main PCB routing overview</title>',
             '<desc id="desc">Generated from supplied board coordinates and embedded footprints. Copper pours are omitted; native CAD is authoritative.</desc>',
             '<rect width="1200" height="1150" fill="#08121f"/>',
             '<g fill="#edf5ff" font-family="Arial,Helvetica,sans-serif">',
             '<text x="64" y="60" font-size="36" font-weight="700">SENTRY / MAIN BOARD</text>',
             f'<text x="66" y="99" font-size="19" fill="#a9bccd">{summary["placed_components"]} placed components  /  {summary["signals"]} signals  /  {summary["vias"]} vias  /  160 × 135.56 mm outline</text>',
             '<text x="66" y="130" font-size="16" fill="#7f9ab2">ESP32-S3 · W5500 · TCA9548A · MCP23017 · sensor / display / camera connectors</text>',
             '</g>',
             f'<g transform="translate(80 1040) scale({scale} {-scale}) translate({-x0} {-y0})">',
             f'<rect x="{x0}" y="{y0}" width="{x1-x0}" height="{y1-y0}" rx="0.1" fill="#12252c" stroke="#e0ba65" stroke-width="0.25"/>']

    def line(wire, color, width=None):
        if wire.get('curve') not in (None, '0'):
            return ''  # This supplied revision has straight routing segments.
        thickness = width if width is not None else max(float(wire.get('width', '0.15')), 0.1)
        return f'<line x1="{wire.get("x1")}" y1="{wire.get("y1")}" x2="{wire.get("x2")}" y2="{wire.get("y2")}" stroke="{color}" stroke-width="{thickness}" stroke-linecap="round"/>'

    for layer, color in [('304', '#45b4d9'), ('1', '#e76760')]:
        for signal in board.findall('./signals/signal'):
            for wire in signal.findall('wire'):
                if wire.get('layer') == layer:
                    parts.append(line(wire, color))
    for signal in board.findall('./signals/signal'):
        for via in signal.findall('via'):
            radius = float(via.get('diameter', str(float(via.get('drill')) + 0.35))) / 2
            parts.append(f'<circle cx="{via.get("x")}" cy="{via.get("y")}" r="{radius}" fill="#d7b666"/><circle cx="{via.get("x")}" cy="{via.get("y")}" r="{float(via.get("drill"))/2}" fill="#08121f"/>')
    for element in elements.values():
        package = packages[(element.get('library'), element.get('package'))]
        rotation = element.get('rot', 'R0')
        angle = float(re.search(r'R([\d.\-]+)', rotation).group(1))
        mirror = -1 if 'M' in rotation else 1
        parts.append(f'<g transform="translate({element.get("x")} {element.get("y")}) rotate({angle}) scale({mirror} 1)">')
        for item in package:
            if item.tag == 'wire' and item.get('layer') in ('21', '22', '51'):
                parts.append(line(item, '#9cb9ad', 0.12))
            elif item.tag == 'smd':
                angle_match = re.search(r'R([\d.\-]+)', item.get('rot', 'R0'))
                angle_pad = float(angle_match.group(1)) if angle_match else 0
                dx, dy = float(item.get('dx')), float(item.get('dy'))
                parts.append(f'<rect x="{-dx/2}" y="{-dy/2}" width="{dx}" height="{dy}" rx="0.06" fill="#e8c87a" transform="translate({item.get("x")} {item.get("y")}) rotate({angle_pad})"/>')
            elif item.tag in ('pad', 'hole'):
                radius = float(item.get('diameter', str(float(item.get('drill')) + 0.6))) / 2
                parts.append(f'<circle cx="{item.get("x")}" cy="{item.get("y")}" r="{radius}" fill="#d8c081"/><circle cx="{item.get("x")}" cy="{item.get("y")}" r="{float(item.get("drill"))/2}" fill="#08121f"/>')
        parts.append('</g>')
    parts.append('<g transform="scale(1 -1)" fill="#d4e5e0" font-family="Arial,Helvetica,sans-serif" font-size="1.15">')
    for name, element in elements.items():
        parts.append(f'<text x="{float(element.get("x"))+1.5}" y="{-float(element.get("y"))-2}">{esc(name)}</text>')
    parts.extend(['</g></g>',
                  '<g font-family="Arial,Helvetica,sans-serif" font-size="18"><circle cx="82" cy="1083" r="6" fill="#e76760"/><text x="99" y="1090" fill="#c8d9e8">Top (1)</text><circle cx="239" cy="1083" r="6" fill="#45b4d9"/><text x="256" y="1090" fill="#c8d9e8">Bottom (304)</text><circle cx="454" cy="1083" r="6" fill="#e8c87a"/><text x="471" y="1090" fill="#c8d9e8">Pads / vias</text>',
                  '<text x="75" y="1125" font-size="15" fill="#7f9ab2">Routing illustration from CAD coordinates; copper pours / exact pad stacks require the native board file.</text></g></svg>'])
    return '\n'.join(parts) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='Verify committed exports without modifying them')
    args = parser.parse_args()
    generated = assets()
    for name, content in generated.items():
        path = ROOT / name
        data = content if isinstance(content, bytes) else content.encode('utf-8')
        if args.check:
            if not path.is_file() or path.read_bytes() != data:
                raise SystemExit('Out-of-date or modified board artifact: ' + name)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    print('PCB source integrity, footprint references and ' + str(len(generated)) + ' derived artifacts PASS')


if __name__ == '__main__':
    main()
