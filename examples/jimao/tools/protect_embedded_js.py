"""Protect Emscripten JS macro tokens before applying the repository C++ formatter."""
from pathlib import Path
import re
ROOT=Path(__file__).resolve().parents[3]
for name in ('source_main.cpp','source_renderer.cpp'):
 p=ROOT/'examples/jimao'/name;s=p.read_text(encoding='utf8')
 if '// clang-format off' in s:continue
 edits=[]
 for match in re.finditer(r'\bEM_ASM(?:_INT)?\s*\(',s):
  start=match.start();at=match.end();depth=1;quote=None;escape=False
  while depth:
   c=s[at]
   if quote:
    if escape:escape=False
    elif c=='\\':escape=True
    elif c==quote:quote=None
   elif c in ('"',"'",'`'):quote=c
   elif c=='(':depth+=1
   elif c==')':depth-=1
   at+=1
  edits.append((start,at))
 for start,end in reversed(edits):s=s[:start]+'\n// clang-format off\n'+s[start:end]+'\n// clang-format on\n'+s[end:]
 p.write_text(s,encoding='utf8')
