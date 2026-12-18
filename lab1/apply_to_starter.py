#!/usr/bin/env python3
"""Copy variant 7 (torus) into the teacher's vulkan-starter-app project."""
from pathlib import Path
import shutil
import sys


def main():
    if len(sys.argv) != 2:
        print('Usage: python apply_to_starter.py PATH_TO_vulkan-starter-app')
        return 1

    source_root = Path(__file__).resolve().parent
    project_root = Path(sys.argv[1]).expanduser().resolve()
    cmake_path = project_root / 'CMakeLists.txt'
    if not cmake_path.is_file() or not (project_root / 'source/graphics_internal.hpp').is_file():
        print('ERROR: expected the original vulkan-starter-app project directory.')
        return 2

    cmake = cmake_path.read_text(encoding='utf-8')
    if 'macro(compile_shader SHADER_FILE)' not in cmake:
        print('ERROR: original CMake shader compilation macro was not found.')
        return 3

    if 'compile_shader(torus.vert)' not in cmake:
        marker = '# compile_shader(example.frag)'
        if marker in cmake:
            cmake = cmake.replace(marker, marker + '\ncompile_shader(torus.vert)\ncompile_shader(torus.frag)', 1)
        else:
            marker = 'add_custom_target(shaders DEPENDS ${_SHADER_BINARIES})'
            if marker not in cmake:
                print('ERROR: CMake shaders target was not found.')
                return 3
            cmake = cmake.replace(marker, 'compile_shader(torus.vert)\ncompile_shader(torus.frag)\n\n' + marker, 1)

    for filename in ('source/application.cpp', 'source/application.hpp',
                     'shaders/torus.vert', 'shaders/torus.frag'):
        destination = project_root / filename
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_root / filename, destination)
        print('Copied', filename)

    cmake_path.write_text(cmake, encoding='utf-8')
    print('Updated CMakeLists.txt. Now configure and build the project.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
