// Records original Z_/j_ construction arguments and rigid bone bindings.
// Geometry is symbolic: this tool cannot access or emit a vertex attribute.
const fs = require('node:fs'), path = require('node:path'), vm = require('node:vm');
const { root, identity, declarations, yaml } = require('./authoring_source.cjs');
class Geometry {
  constructor(kind, args) { this.kind = kind; this.args = args; this.transforms = []; }
  clone() { const g = new Geometry(this.kind, this.args); g.transforms = this.transforms.slice(); return g; }
  rotateX(v) { this.transforms.push(['rx', v]); return this; }
  rotateY(v) { this.transforms.push(['ry', v]); return this; }
  rotateZ(v) { this.transforms.push(['rz', v]); return this; }
  scale(x, y, z) { this.transforms.push(['s', x, y, z]); return this; }
  translate(x, y, z) { this.transforms.push(['t', x, y, z]); return this; }
}
class Rig {
  constructor() { this.bones = []; this.parts = []; }
  bone(name, parent, x = 0, y = 0, z = 0) {
    const parentIndex = parent === null ? -1 : this.bones.findIndex(b => b.name === parent);
    if (parent !== null && parentIndex < 0) throw Error('JIMAO-RIG-PARENT');
    this.bones.push({ name, parent: parentIndex, local: [x, y, z] });
  }
  add(slot, bone, geometry, color = [1, 1, 1], normalTint = true) {
    const index = this.bones.findIndex(b => b.name === bone);
    if (index < 0 || !(geometry instanceof Geometry)) throw Error('JIMAO-RIG-PART');
    this.parts.push({ slot, bone: index, geometry, color, normalTint }); return this;
  }
  build(slots) { return { bones: this.bones, parts: this.parts, slots }; }
}
const primitive = kind => (...args) => new Geometry(kind, args);
class Torus extends Geometry { constructor(...args) { super('torus', args); } }
class Sphere extends Geometry { constructor(...args) { super('sphere', args); } }
class Lathe extends Geometry { constructor(points, segments) { super('lathe', [points.map(p => [p.x, p.y]), segments]); } }
class Ring extends Geometry { constructor(...args) { super('ring', args); } }
class Cone extends Geometry { constructor(...args) { super('cone', args); } }
class Vec2 { constructor(x, y) { this.x = x; this.y = y; } }
const context = { Math, iu: Rig, Wi: primitive('roundedBox'), ot: primitive('cylinder'),
  Ci: Torus, ls: Sphere, ar: Lathe, Ae: Vec2, O0: Ring, Ua: Cone,
  Fn: (points, radius = .03, radial = 8, closed = false, tension = 0) => new Geometry('tube', [points, radius, radial, closed, tension]),
  Dc: (g, { p = [0, 0, 0], r = [0, 0, 0], s = 1 } = {}) => {
    g = g.clone(); g.transforms.push(['trs', p, r, typeof s === 'number' ? [s, s, s] : s]); return g;
  },
  su: (a, b, bottomRadius, topRadius = bottomRadius, segments = 8) =>
    new Geometry('rod', [a, b, bottomRadius, topRadius, segments]) };
const symbols = ['Ss','vm','Ts','s0','ga','Of','As','Yn','an','IC','zC','va','ft','Ce','ds','Ro','Si','Ur','$_','Yv','kC','$v','xm','FC','Z_','j_'];
vm.runInNewContext(declarations(symbols) + '\nglobalThis.models={hound:Z_(),gull:j_()};', context, { timeout: 5000 });
const data = { type: 'JimaoRigRecipes', contractVersion: 1, sourceSha256: identity,
  runtimeGeneration: 'C++/Slang', containsGeneratedVertices: false, containsGeneratedPixels: false,
  models: context.models };
fs.writeFileSync(path.join(root, 'assets/rig-recipes.yaml'), yaml(data) + '\n');
console.log(Object.entries(context.models).map(([n, r]) => `${n}: ${r.bones.length} bones, ${r.parts.length} part recipes`).join('; '));
