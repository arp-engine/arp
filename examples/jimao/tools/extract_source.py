"""Deterministic source adapter. The input is artwork/code, never build instructions."""
import argparse
import hashlib
import re
from pathlib import Path

EXPECTED = '9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966'
ROOT = Path(__file__).resolve().parents[1]


def extract(path):
    raw = path.read_bytes()
    assert hashlib.sha256(raw).hexdigest() == EXPECTED, 'JIMAO-SOURCE-IDENTITY'
    html = raw.decode('utf-8-sig')
    start, end = html.index('<script>') + 8, html.rindex('</script>')
    js = html[start:end].strip()
    entry = 'QC().catch(i=>bM(i&&i.stack||i));})();'
    assert js.count(entry) == 1
    # Keep original factories and gameplay; replace only the final entry point.
    tune=re.search(r'g=(\{volSunScale:[^}]+\})',js).group(1)
    exports = '''window.JimaoSource={postTune:POST_TUNE,THREE:lt,boot:QC,materials:Gg,sets:c3,definitions:l1,
      scene:C1,backdrop:pv,ground:O1,weapon:dm,weaponGeometry:w_,enemies:Em,
      physics:d3,props:Yg,events:Dy,rng:il,quality:zy,sun:Mn,environment:en,sky:Hy,noise:Oy,fitShadow:Gy,softShadow:qy,
      makeRenderer:(canvas)=>new gf({canvas,antialias:false}),
      postSource:{common:Js,exposure:Og,grade:nA,final:iA,down:J6,up:K6,streak:Q6,adapt:eA,dirt:tA,depth:X6,ao:Y6,volume:$6,blur:$y,composite:Z6,motion:j6},
      procedural:{common:e3,surfaces:Tn,normal:i3,copy:s3},
      shaderChunks:{material:mA,map:gA,roughness:vA,metalness:xA,normal:yA,
        apronCommon:TR,apronMap:AR,apronReflection:RR,seaCommon:zR,seaMap:DR,seaOpaque:LR,seaVertex:CR,
        weaponCommon:AC,weaponRoughness:RC,weaponNormal:CC},
      installRenderer(factory){Hg=factory;},
      installGenerator(generator){window.__jimaoGenerateSet=generator;}};})();'''.replace('POST_TUNE',tune)
    js = js.replace(entry, exports).replace('getElementById("view")', 'getElementById("canvas")')
    marker = 'function A(O){let q=p.get(O);'
    assert js.count(marker) == 1
    js = js.replace(marker, '''function A(O){if(window.__jimaoGenerateSet)return window.__jimaoGenerateSet(O,c3[O]);let q=p.get(O);''')
    # Original boot's silent module stubs are forbidden at the adaptation boundary.
    marker = 'if(console.error(`[boot] module "${h}" failed: ${x&&x.stack||x}`),d||!dr[h])throw x;t[h]=dr[h]()'
    assert js.count(marker) == 1
    js = js.replace(marker, 'throw x')
    # Publish the exact original planar exclusion binding, including splash which
    # the ground public object otherwise omits. Never infer it from mesh names.
    marker='let y=zb(i,v.uniforms,[v.mesh,g.mesh,x.rain,x.splash]);'
    assert js.count(marker)==1
    js=js.replace(marker,marker+'y.sourceExcluded=[v.mesh,g.mesh,x.rain,x.splash];')
    marker='catch(h){console.error("[boot] render.onLevelReady failed: "+(h&&h.stack||h))}'
    assert js.count(marker)==1
    js=js.replace(marker,'catch(h){throw h}')
    marker_start='let D=l1[O];D||'
    marker_end='let G=!!q.triplanar'
    begin=js.index(marker_start)
    finish=js.index(marker_end,begin)
    js=js[:begin]+'let D=l1[O];if(!D)throw Error("JIMAO-SOURCE-MATERIAL-DEFINITION "+O);let C=A(D.set);'+js[finish:]
    out = ROOT / 'web/source'
    out.mkdir(parents=True, exist_ok=True)
    (out / 'original.cpu.js').write_text('// Source SHA256: '+EXPECTED+'\n'+js, encoding='utf-8')
    # Original DOM, styles, Chinese HUD and menus. Emscripten only owns presentation canvas.
    shell = html[:start-8] + '''<script>var Module={canvas:document.getElementById('canvas')};</script>
<script src="source/original.cpu.js"></script>
<script src="source/surface-kinds.js"></script>
<script src="source/arp-adapter.js"></script>
{{{ SCRIPT }}}
''' + html[end+9:]
    shell = shell.replace('id="view"', 'id="canvas" data-arp="WebGPU"').replace('#view', '#canvas')
    (out / 'shell.html').write_text(shell, encoding='utf-8')
    (out / 'provenance.yaml').write_text('type: JimaoSourceAdapter\ncontractVersion: 1\nsourceSha256: '+EXPECTED+
      '\nunits: metres\naxes: right-handed-y-up\nsourceLibrary: Three-r180-CPU\nstatus: Prototype\n', encoding='utf-8')
    print('Extracted exact source factories, original HUD/menu DOM; source identity verified.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('source', type=Path)
    extract(parser.parse_args().source)
