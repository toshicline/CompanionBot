#!/usr/bin/env python3
"""Convert a ROS occupancy-map YAML/PGM pair into a Gazebo SDF world.

Each horizontal run of occupied cells is extruded into a rectangular wall.
Unknown cells are left empty. Height is assumed, not measured by 2D LiDAR.
"""
import argparse
from pathlib import Path
import xml.etree.ElementTree as ET

import numpy as np
from PIL import Image
import yaml


def add_box(link, name, pose, size, color=None):
    for kind in ('collision', 'visual'):
        element = ET.SubElement(link, kind, name=f'{name}_{kind}')
        ET.SubElement(element, 'pose').text = ' '.join(f'{v:.6f}' for v in pose)
        geometry = ET.SubElement(element, 'geometry')
        ET.SubElement(ET.SubElement(geometry, 'box'), 'size').text = (
            ' '.join(f'{v:.6f}' for v in size)
        )
        if kind == 'visual' and color is not None:
            material = ET.SubElement(element, 'material')
            ET.SubElement(material, 'ambient').text = color
            ET.SubElement(material, 'diffuse').text = color


def convert(yaml_path, output_path, wall_height, ground):
    yaml_path = Path(yaml_path).expanduser().resolve()
    with yaml_path.open('r', encoding='utf-8') as file:
        config = yaml.safe_load(file)

    image_path = Path(config['image']).expanduser()
    if not image_path.is_absolute():
        image_path = yaml_path.parent / image_path

    pixels = np.asarray(Image.open(image_path).convert('L'), dtype=np.float32)
    height_pixels, width_pixels = pixels.shape
    resolution = float(config['resolution'])
    origin = [float(v) for v in config['origin']]
    occupied_threshold = float(config.get('occupied_thresh', 0.65))
    negate = int(config.get('negate', 0))

    if resolution <= 0 or wall_height <= 0:
        raise ValueError('Resolution and wall height must be positive')
    if len(origin) != 3:
        raise ValueError('YAML origin must be [x, y, yaw]')
    if not 0 <= occupied_threshold <= 1 or negate not in (0, 1):
        raise ValueError('Invalid occupancy threshold or negate setting')
    if config.get('mode', 'trinary') == 'raw':
        raise ValueError('Raw-mode maps are not supported by this converter')

    probability = pixels / 255.0 if negate else (255.0 - pixels) / 255.0
    occupied = probability > occupied_threshold

    sdf = ET.Element('sdf', version='1.7')
    world = ET.SubElement(sdf, 'world', name='satop_world')
    ET.SubElement(world, 'gravity').text = '0 0 -9.81'
    ET.SubElement(world, 'include').append(ET.Element('uri'))
    world.find('./include/uri').text = 'model://sun'

    model = ET.SubElement(world, 'model', name='satop_environment')
    ET.SubElement(model, 'static').text = 'true'
    ET.SubElement(model, 'pose').text = (
        f'{origin[0]:.6f} {origin[1]:.6f} 0 0 0 {origin[2]:.6f}'
    )
    link = ET.SubElement(model, 'link', name='environment')

    if ground:
        map_w = width_pixels * resolution
        map_h = height_pixels * resolution
        add_box(link, 'floor', (map_w / 2, map_h / 2, -0.05, 0, 0, 0),
                (map_w, map_h, 0.10), '0.7 0.7 0.7 1')

    count = 0
    for row in range(height_pixels):
        col = 0
        while col < width_pixels:
            if not occupied[row, col]:
                col += 1
                continue
            start = col
            while col < width_pixels and occupied[row, col]:
                col += 1
            # Image row zero is the TOP; map y increases upward.
            x = (start + col) * resolution / 2.0
            y = (height_pixels - row - 0.5) * resolution
            wall_length = (col - start) * resolution
            add_box(link, f'wall_{count:05d}',
                    (x, y, wall_height / 2, 0, 0, 0),
                    (wall_length, resolution, wall_height),
                    '0.45 0.52 0.62 1')
            count += 1

    if count == 0:
        print('WARNING: No occupied cells found. Check map thresholds/negate.')

    ET.indent(sdf, space='  ')
    output_path = Path(output_path).expanduser().resolve()
    output_path.parent.mkdir(parents=True, exist_ok=True)
    ET.ElementTree(sdf).write(output_path, encoding='utf-8', xml_declaration=True)
    print(f'Saved: {output_path}')
    print(f'Map dimensions: {width_pixels * resolution:.2f} x {height_pixels * resolution:.2f} m')
    print(f'Wall segments: {count} | Wall height: {wall_height:.2f} m')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('map_yaml', help='ROS map YAML (refers to the PGM image)')
    parser.add_argument('-o', '--output', default='satop_world.sdf')
    parser.add_argument('--wall-height', type=float, default=2.0)
    parser.add_argument('--no-ground', action='store_true')
    args = parser.parse_args()
    convert(args.map_yaml, args.output, args.wall_height, not args.no_ground)
