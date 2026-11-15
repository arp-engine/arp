"""Exercise original gameplay through browser keyboard/mouse events, using source-owned fixtures."""
import argparse
import json
import time
from pathlib import Path
from source_browser import SourceBrowser


class OriginalControlsSmoke:
    def __init__(self, browser):
        self.browser = browser
        self.checks = []

    def wait(self, expression, timeout=100):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.browser.js(expression):
                return
            time.sleep(.15)
        raise AssertionError(expression)

    def key(self, code, down):
        self.browser.call('Input.dispatchKeyEvent', dict(type='keyDown' if down else 'keyUp', code=code, key=code[3:] if code.startswith('Key') else code))

    def mouse(self, button, down):
        self.browser.call('Input.dispatchMouseEvent', dict(type='mousePressed' if down else 'mouseReleased', button=button, buttons=(1 if button == 'left' else 2) if down else 0, x=640, y=360, clickCount=1))

    def frames(self, count):
        frame = self.browser.js('Module.jimaoSourceFrames')
        self.wait(f'Module.jimaoSourceFrames>={frame+count}')

    def passed(self, name):
        self.checks.append(name)
        print('PASS', name, flush=True)

    def run(self):
        b = self.browser
        b.call('Page.bringToFront')
        b.wait()
        b.js('__G.game.start({skipIntro:true});__G.player.invulnerable=true;__G.input.mode="drag"')
        self.frames(3)
        assert b.js('__G.game.state==="playing"')
        self.passed('original start/reset')
        position = b.js('__G.player.pos.toArray()')
        self.key('KeyW', True)
        self.frames(8)
        self.key('KeyW', False)
        assert b.js(f'__G.player.pos.distanceTo(new JimaoSource.THREE.Vector3(...{position}))>.1')
        self.passed('W movement with original collision and acceleration')
        yaw = b.js('__G.player.yaw')
        self.key('KeyL', True)
        self.frames(5)
        self.key('KeyL', False)
        assert b.js(f'Math.abs(__G.player.yaw-({yaw}))>.01')
        self.passed('keyboard camera look')
        self.mouse('right', True)
        self.wait('__G.weapon.ads>.5')
        self.mouse('right', False)
        self.wait('__G.weapon.ads<.1')
        self.passed('mouse ADS and release animation')
        ammo = b.js('__G.weapon.ammo')
        self.mouse('left', True)
        self.wait(f'__G.weapon.ammo<{ammo}')
        self.mouse('left', False)
        self.passed('mouse fire consumes original PAC9 ammunition')
        self.key('KeyR', True)
        self.frames(2)
        self.key('KeyR', False)
        self.wait('__G.weapon.ammo===__G.weapon.magSize&&__G.weapon.state==="idle"')
        assert b.js('__G.weapon.reserve<150')
        self.passed('R reload and original reserve transfer')
        b.js('__G.game.pause()')
        assert b.js('__G.game.state==="paused"')
        b.js('__G.game.resume();__G.input.mode="drag"')
        self.wait('__G.game.state==="playing"')
        self.passed('original pause/resume')
        for index in range(b.js('__G.game.run.relays.length')):
            # Source objective coordinates are the fixture; E still runs the real
            # range/progress/cut/wave logic. No debugCut or gameplay test hooks.
            b.js(f'__G.player.pos.copy(__G.game.run.relays[{index}].o.pos);__G.player.vel.set(0,0,0)')
            self.frames(3)
            # Let the original collision solver choose a legal standing point,
            # then face the source objective from that actual point.
            b.js(f'(()=>{{const p=__G.player.pos,r=__G.game.run.relays[{index}].o.pos;__G.player.yaw=Math.atan2(p.x-r.x,p.z-r.z);__G.player.pitch=0}})()')
            self.frames(2)
            self.key('KeyE', True)
            self.wait(f'__G.game.run.relays[{index}].cut')
            self.key('KeyE', False)
            self.passed(f'E interaction relay {index+1}')
        b.js('__G.player.pos.copy(__G.level.extraction.pos);__G.player.vel.set(0,0,0)')
        self.wait('__G.game.state==="complete"')
        self.passed('original extraction and complete state')
        b.js('__G.game.start({skipIntro:true,quick:true});__G.player.invulnerable=false;__G.player.damage(1000)')
        self.wait('__G.game.state==="dead"')
        self.passed('original damage/death flow')
        b.js('__G.game.start({skipIntro:true,quick:true});__G.player.invulnerable=true;__G.input.mode="drag"')
        self.frames(4)
        assert b.js('__G.game.state==="playing"&&__G.weapon.ammo===30&&__G.game.run.cut===0&&__G.player.health===100')
        self.passed('death retry restores health, ammo and objectives')
        missing = b.js('(()=>{const known=new Set(ArpSource.buckets.flatMap(b=>b.members.map(m=>m.mesh))),missing=[];__G.scene.traverse(m=>{if(m.isMesh&&m.name!=="sky"&&!known.has(m))missing.push(m.name)});return missing})()')
        assert not missing, missing
        self.passed('scene membership remains bound after restart')
        state = b.state()
        assert not state.get('fatal') and not state.get('errors') and not state.get('gpuErrors'), state
        return dict(success=True, checks=self.checks, state=state)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--output', type=Path, default=Path('build/jimao-evidence/source-controls.json'))
    args = parser.parse_args()
    smoke = OriginalControlsSmoke(SourceBrowser())
    try:
        result = smoke.run()
    except Exception as error:
        result = dict(success=False, checks=smoke.checks, error=repr(error), state=smoke.browser.state())
    args.output.write_text(json.dumps(result, indent=2), encoding='utf-8')
    smoke.browser.screenshot(args.output.with_suffix('.png'))
    print(json.dumps(result, ensure_ascii=False), flush=True)
    raise SystemExit(0 if result['success'] else 1)
