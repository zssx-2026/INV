// Makes an older checkout buildable with the GCC 9.3 toolchain on this machine.
// Idempotent: every edit checks whether it already applied.
import fs from 'fs';

const read = (p) => fs.readFileSync(p, 'utf8');
const write = (p, s) => fs.writeFileSync(p, s, 'utf8');
let changed = 0;

// ---------------------------------------------------------------- CMakeLists
{
  const p = 'CMakeLists.txt';
  let s = read(p);
  const plain = 'add_library(vd_core STATIC ${VD_CORE_SOURCES} $<TARGET_OBJECTS:vd_asm>)';
  if (s.includes(plain)) {
    s = s.replace(
      plain,
      ['if(VD_HAVE_CRC64_ASM)',
       '  add_library(vd_core STATIC ${VD_CORE_SOURCES} $<TARGET_OBJECTS:vd_asm>)',
       'else()',
       '  add_library(vd_core STATIC ${VD_CORE_SOURCES})',
       'endif()'].join('\n')
    );
    changed++;
  }
  if (!s.includes('_WIN32_WINNT')) {
    const key = '-Wno-unused-parameter>)';
    const i = s.indexOf(key);
    if (i >= 0) {
      const at = i + key.length;
      s = s.slice(0, at) + '\n  add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)' + s.slice(at);
      changed++;
    }
  }
  write(p, s);
}

// ---------------------------------------------------------------- tls.cpp
{
  const p = 'src/core/remote/net/tls.cpp';
  if (fs.existsSync(p)) {
    let s = read(p);
    if (!s.includes('SCH_USE_STRONG_CRYPTO 0x00400000')) {
      const anchor = '#include "socket.h"';
      if (s.includes(anchor)) {
        const shim = [
          anchor,
          '',
          '#ifndef SCH_USE_STRONG_CRYPTO',
          '#define SCH_USE_STRONG_CRYPTO 0x00400000',
          '#endif',
          '#ifndef SP_PROT_TLS1_2_CLIENT',
          '#define SP_PROT_TLS1_2_CLIENT 0x00000800',
          '#endif',
          '#ifndef SECBUFFER_APPLICATION_PROTOCOLS',
          '#define SECBUFFER_APPLICATION_PROTOCOLS 0x20',
          '#endif',
        ].join('\n');
        s = s.replace(anchor, shim, 1);
        changed++;
      }
    }
    // ALPN blob types: replace the SDK names with local ones when the SDK has no
    // such type (only the macro).
    if (s.includes('reinterpret_cast<SEC_APPLICATION_PROTOCOLS*>(blob.data())')) {
      s = s.replace(
        'std::vector<char> blob(sizeof(SEC_APPLICATION_PROTOCOLS) + protocol.size(), 0);',
        'struct VdAlpnList { unsigned long proto_nego_ext; unsigned short protocol_list_size; unsigned char protocol_list[1]; };\n' +
        'struct VdAlpnProtocols { unsigned long protocol_lists_size; VdAlpnList protocol_lists[1]; };\n' +
        '  std::vector<char> blob(sizeof(VdAlpnProtocols) + protocol.size(), 0);'
      );
      s = s.replace('reinterpret_cast<SEC_APPLICATION_PROTOCOLS*>(blob.data())', 'reinterpret_cast<VdAlpnProtocols*>(blob.data())');
      s = s.replace('head->ProtocolListsSize', 'head->protocol_lists_size');
      s = s.replace('sizeof(SEC_APPLICATION_PROTOCOL_LIST) + protocol.size()', 'sizeof(VdAlpnList) + protocol.size()');
      s = s.replace('reinterpret_cast<SEC_APPLICATION_PROTOCOL_LIST*>(head->ProtocolLists)', 'reinterpret_cast<VdAlpnList*>(head->protocol_lists)');
      s = s.replace('list->ProtoNegoExt = static_cast<SEC_APPLICATION_PROTOCOL_NEGOTIATION_EXT>(2);', 'list->proto_nego_ext = 2;');
      s = s.replace('list->ProtocolListSize = static_cast<USHORT>(protocol.size() + 1);', 'list->protocol_list_size = static_cast<unsigned short>(protocol.size() + 1);');
      s = s.replace('list->ProtocolList[0] = static_cast<BYTE>(protocol.size());', 'list->protocol_list[0] = static_cast<unsigned char>(protocol.size());');
      s = s.replace('std::memcpy(&list->ProtocolList[1], protocol.data(), protocol.size());', 'std::memcpy(&list->protocol_list[1], protocol.data(), protocol.size());');
      changed++;
    }
    write(p, s);
  }
}

// ---------------------------------------------------------------- socket.cpp
{
  const p = 'src/core/remote/net/socket.cpp';
  if (fs.existsSync(p)) {
    let s = read(p);
    const old = 'for (ADDRINFOEXW* it = result; it; it = it->ai_next) {';
    if (s.includes(old)) {
      s = s.replace(old, 'for (ADDRINFOEXW* it = result; it; it = reinterpret_cast<ADDRINFOEXW*>(it->ai_next)) {');
      changed++;
    }
    write(p, s);
  }
}

console.log('patched ' + changed + ' spots for the GCC 9.3 toolchain');
