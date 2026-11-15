// Build-only parameter recorder for the source PAC9 construction function.
const fs = require('node:fs'), path = require('node:path'), vm = require('node:vm'), acorn = require('acorn');
const { root, identity, declarations, yaml } = require('./authoring_source.cjs');
class Geometry {
  constructor(kind, args) { this.kind = kind; this.args = args; this.transforms = []; }
  rotateX(v) { this.transforms.push(['rx', v]); return this; }
  rotateY(v) { this.transforms.push(['ry', v]); return this; }
  rotateZ(v) { this.transforms.push(['rz', v]); return this; }
  translate(...v) { this.transforms.push(['t', ...v]); return this; }
}
const command = kind => (...args) => new Geometry(kind, args);
let program = declarations(['w_']);
const fn = acorn.parse(program, { ecmaVersion: 'latest' }).body[0];
const squeeze = fn.body.body.find(n => n.type === 'ForOfStatement' && n.right.type === 'ArrayExpression'
  && n.right.elements.map(e => e.value).join(',') === 'ano,gun,poly,plain,bolt');
if (!squeeze) throw Error('JIMAO-WEAPON-DEFORMATION-CONTRACT');
const limits = {};
function number(n) { if (n.type === 'Literal' && typeof n.value === 'number') return n.value;
  if (n.type === 'UnaryExpression' && n.operator === '-') return -number(n.argument);
  throw Error('JIMAO-WEAPON-NUMERIC-CONTRACT'); }
function inspect(n) {
  if (!n || typeof n !== 'object') return;
  if (n.type === 'BinaryExpression' && n.left.type === 'CallExpression' && n.left.callee.type === 'MemberExpression') {
    if (n.left.callee.property.name === 'getZ' && n.operator === '>') limits.zGreater = number(n.right);
    if (n.left.callee.property.name === 'getY' && n.operator === '<') limits.yLess = number(n.right);
  }
  for (const v of Object.values(n)) if (Array.isArray(v)) v.forEach(inspect); else inspect(v);
}
inspect(squeeze);
if (Object.keys(limits).sort().join(',') !== 'yLess,zGreater') throw Error('JIMAO-WEAPON-DEFORMATION-LIMITS');
program = program.slice(0, squeeze.start) + 'for(const slot of ["ano","gun","poly","plain","bolt"])ie[slot].deformations.push({...deformation,xScale:mi.squeeze});' + program.slice(squeeze.end);
const context = { Math, deformation: { type: 'receiverSqueeze', ...limits },
  Rt: (w,h,d,b,x,y,z,color,wear=0,r=null) => new Geometry('weaponBox',[w,h,d,b,x,y,z,color,wear,r]),
  xr: (profile,from,to,bevel,color,wear=0,holes=null) => new Geometry('weaponExtrusion',[profile,from,to,bevel,color,wear,holes,true]),
  qo: (profile,from,to,bevel,color,wear=0,holes=null) => new Geometry('weaponExtrusion',[profile,from,to,bevel,color,wear,holes,false]),
  Cn: (profile,segments,color,wear=0,x=0,y=0,tint=null) => {
    let radialTint=null;
    if(tint) {
      const n=acorn.parse('('+tint.toString()+')',{ecmaVersion:'latest'}).body[0].expression;
      const b=n.body;
      if(b.type!=='ConditionalExpression'||b.test.type!=='BinaryExpression'||b.test.operator!=='<'
          ||b.test.left.name!==n.params[0].name||b.consequent.type!=='ArrayExpression'||b.alternate.name!==n.params[2].name)
        throw Error('JIMAO-WEAPON-RADIAL-TINT-CONTRACT');
      radialTint={radiusBelow:number(b.test.right),color:b.consequent.elements.map(number)};
    }
    return new Geometry('weaponLathe',[profile,segments,color,wear,x,y,radialTint]);
  },
  Fi: command('weaponPin'),
  Fn: (points,radius=.03,radial=8,closed=false,tension=0) => new Geometry('tube',[points,radius,radial,closed,tension]),
  sm: (geometry,color,wear=0) => { geometry.paint={color,wear};return geometry; },
  Ii: parts => ({ parts, deformations: [], computeBoundingSphere() {} }) };
vm.runInNewContext(declarations(['mi','Dv','fC'])+'\n'+program+'\nglobalThis.weapon=w_();',context,{timeout:5000});
const models=Object.fromEntries(Object.entries(context.weapon).map(([name,{parts,deformations}])=>[name,{parts,deformations}]));
fs.writeFileSync(path.join(root,'assets/weapon-recipes.yaml'),yaml({type:'JimaoWeaponRecipes',contractVersion:1,sourceSha256:identity,
  runtimeGeneration:'C++/Slang',containsGeneratedVertices:false,containsGeneratedPixels:false,models})+'\n');
console.log(Object.entries(models).map(([n,r])=>`${n}: ${r.parts.length} construction recipes`).join('; '));
