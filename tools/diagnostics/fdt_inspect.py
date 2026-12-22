"""Minimal read-only flattened-device-tree parser for deployment verification."""
import struct

def parse(data):
    magic,total,off_struct,off_strings,_,_,_,_,size_strings,size_struct=struct.unpack_from('>10I',data)
    assert magic==0xd00dfeed and total<=len(data)
    strings=data[off_strings:off_strings+size_strings]
    nodes,locations,stack={},{},[]
    pos=off_struct
    while pos < off_struct+size_struct:
        token=struct.unpack_from('>I',data,pos)[0]
        pos+=4
        if token==1:
            end=data.index(b'\0',pos)
            name=data[pos:end].decode()
            stack.append(name)
            path='/'.join(stack) or '/'
            nodes[path]={}
            pos=(end+4)&~3
        elif token==2:
            stack.pop()
        elif token==3:
            length,name_offset=struct.unpack_from('>II',data,pos)
            pos+=8
            end=strings.index(b'\0',name_offset)
            name=strings[name_offset:end].decode()
            path='/'.join(stack) or '/'
            nodes[path][name]=data[pos:pos+length]
            locations[(path,name)]=(pos,length)
            pos=(pos+length+3)&~3
        elif token==4:
            pass
        elif token==9:
            assert not stack
            return nodes,locations
        else:
            raise ValueError(f'Unexpected FDT token {token} at {pos-4}')
    raise ValueError('Missing FDT end')

def cells(data):
    assert len(data)%4==0
    return list(struct.unpack('>'+str(len(data)//4)+'I',data))
