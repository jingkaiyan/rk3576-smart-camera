"""Read FDT nodes and property offsets for BSP image verification."""

import struct

BEGIN_NODE = 1
END_NODE = 2
PROPERTY = 3
NOP = 4
END = 9


def parse(data):
    header = struct.unpack_from('>10I', data)
    magic, total_size, structure_offset, strings_offset = header[:4]
    strings_size, structure_size = header[8:10]
    assert magic == 0xd00dfeed and total_size <= len(data)
    strings = data[strings_offset:strings_offset + strings_size]
    nodes = {}
    locations = {}
    stack = []
    cursor = structure_offset

    while cursor < structure_offset + structure_size:
        token = struct.unpack_from('>I', data, cursor)[0]
        cursor += 4
        if token == BEGIN_NODE:
            name_end = data.index(b'\0', cursor)
            stack.append(data[cursor:name_end].decode())
            path = '/'.join(stack) or '/'
            nodes[path] = {}
            cursor = (name_end + 4) & ~3
        elif token == END_NODE:
            stack.pop()
        elif token == PROPERTY:
            length, name_offset = struct.unpack_from('>II', data, cursor)
            cursor += 8
            name_end = strings.index(b'\0', name_offset)
            name = strings[name_offset:name_end].decode()
            path = '/'.join(stack) or '/'
            nodes[path][name] = data[cursor:cursor + length]
            locations[(path, name)] = (cursor, length)
            cursor = (cursor + length + 3) & ~3
        elif token == NOP:
            continue
        elif token == END:
            assert not stack
            return nodes, locations
        else:
            raise ValueError(f'Unexpected FDT token {token} at {cursor - 4}')
    raise ValueError('Missing FDT end token')


def cells(data):
    assert len(data) % 4 == 0
    return list(struct.unpack('>' + str(len(data) // 4) + 'I', data))
