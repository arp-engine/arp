// Build-time extraction of static markup and CSS only; native C++ owns all
// interaction, animation, settings and HUD state in the shipped application.
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm'),acorn=require('acorn');
const {root,source,identity,declarations,yaml}=require('./authoring_source.cjs');
const menuSource=declarations(['pM']),ast=acorn.parse(menuSource,{ecmaVersion:'latest'});
let template;
function walk(n){if(!n||typeof n!=='object')return;if(n.type==='AssignmentExpression'&&n.left.type==='MemberExpression'&&n.left.property.name==='innerHTML'&&n.right.type==='TemplateLiteral')template=n.right;for(const [k,v]of Object.entries(n))if(k!=='start'&&k!=='end'){if(Array.isArray(v))v.forEach(walk);else walk(v);}}
walk(ast);if(!template)throw Error('JIMAO-UI-MENU-TEMPLATE');
const context=vm.createContext({});vm.runInContext(declarations(['dM','$C','ZC']),context);
let menu='';for(let i=0;i<template.quasis.length;++i){menu+=template.quasis[i].value.cooked;if(i<template.expressions.length){const n=template.expressions[i];menu+=vm.runInContext(menuSource.slice(n.start,n.end),context);}}
// Exact source CSS, with none of the source program's scripts.
const historical=fs.readFileSync(path.join(root,'web/source/shell.html'),'utf8');
const style=historical.match(/<style>([\s\S]*?)<\/style>/);if(!style)throw Error('JIMAO-UI-SOURCE-CSS');
const shell='<!doctype html>\n<html lang="zh-CN"><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover"><title>几猫 · ARP WebGPU</title><style>'+style[1]+'</style></head>\n<body><div id="app"><canvas id="canvas" tabindex="0"></canvas><div id="ui"></div><div id="boot"><div class="boot-mark">几猫</div><div class="boot-sub" id="boot-msg">正在生成港区</div><div class="boot-bar"><i id="boot-fill"></i></div></div><pre id="fatal" hidden></pre></div>\n<script>window.__errors=[];window.addEventListener("error",e=>window.__errors.push(String(e.error||e.message)));window.addEventListener("unhandledrejection",e=>{window.__fatal=String(e.reason?.stack||e.reason);});var Module={canvas:document.getElementById("canvas"),print:console.log,printErr:console.error,onAbort:function(e){const f=document.getElementById("fatal");f.hidden=false;f.textContent=String(e);window.__fatal=String(e);}};</script>\n{{{ SCRIPT }}}\n</body></html>\n';
fs.writeFileSync(path.join(root,'web/native-shell.html'),shell);
fs.writeFileSync(path.join(root,'assets/native-ui.arpui'),yaml({type:'JimaoBrowserUI',contractVersion:1,sourceSha256:identity,menu})+'\n');
console.log('Wrote native UI YAML and script-free source CSS shell; validation deferred.');
