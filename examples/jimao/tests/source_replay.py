"""Replay source port captures: inspect material pixels and matrix payloads."""
import json,os,struct,traceback,sys,math
from pathlib import Path
import renderdoc as rd
out=Path(os.environ['ARP_JIMAO_EVIDENCE']);root=Path(json.loads((out/'config.json').read_text())['root']);sys.path.insert(0,str(root/'tests/tools'))
from analyze_ui_text_renderdoc import flatten,descriptor_resource,texture_bytes,rgba8_pixels,write_bmp
reports=[]
try:
 for ordinal,path in enumerate(json.loads((out/'captures.json').read_text())):
  cap=rd.OpenCaptureFile();cap.OpenFile(path,'',None);status,c=cap.OpenCapture(rd.ReplayOptions(),None)
  if status.code!=rd.ResultCode.Succeeded:raise RuntimeError(str(status))
  try:
   if c.GetAPIProperties().pipelineType!=rd.GraphicsAPI.D3D12:continue
   textures={t.resourceId:t for t in c.GetTextures()};resources={r.resourceId:r.name for r in c.GetResources()};draws=[];final=None;materialTextures=set();matrixProbes=[];caster=None
   for action in flatten(c.GetRootActions()):
    if not action.flags&rd.ActionFlags.Drawcall:continue
    c.SetFrameEvent(action.eventId,True);p=c.GetPipelineState();targets=[descriptor_resource(t) for t in p.GetOutputTargets()];targets=[t for t in targets if t in textures]
    if not targets:continue
    tex=textures[targets[0]];streams=[b for b in p.GetVBuffers() if b.resourceId!=rd.ResourceId.Null()];blocks=p.GetConstantBlocks(rd.ShaderStage.Vertex)
    draw=dict(event=action.eventId,vertices=action.numIndices,extent=[tex.width,tex.height],strides=[b.byteStride for b in streams],name=resources.get(p.GetGraphicsPipelineObject(),''))
    if streams and streams[0].byteStride==96 and action.numIndices>0 and blocks:
     d=blocks[0].descriptor;shader=p.GetShaderReflection(rd.ShaderStage.Vertex);size=min(shader.constantBlocks[0].byteSize,d.byteSize,256);raw=bytes(c.GetBufferData(d.resource,d.byteOffset,size));draw['constants']=list(struct.unpack('<'+'f'*(len(raw)//4),raw));matrix=struct.unpack_from('<16f',raw)
     if len(raw)==64:caster=raw[:64]
     elif len(raw)>=256 and caster:draw['sameShadowMatrix']=raw[64:128]==caster
     vertex=bytes(c.GetBufferData(streams[0].resourceId,streams[0].byteOffset,96*min(3,action.numIndices)));post=c.GetPostVSData(0,0,rd.MeshDataStage.VSOut);values=bytes(c.GetBufferData(post.vertexResourceId,post.vertexByteOffset,post.vertexByteStride*min(3,post.numIndices)))
     errors=[]
     ordinary=len(blocks)==1 and (len(raw)==64 or (len(raw)>=256 and struct.unpack_from('<f',raw,224)[0]<7 and abs(struct.unpack_from('<f',raw,224)[0]-3)>.1))
     for i in range(min(3,action.numIndices,post.numIndices) if ordinary else 0):
      v=struct.unpack_from('<3f',vertex,i*96)+(1,);expected=[sum(matrix[row*4+k]*v[k] for k in range(4)) for row in range(4)];actual=struct.unpack_from('<4f',values,i*post.vertexByteStride);errors.append(max(abs(x-y) for x,y in zip(expected,actual)))
     if errors:matrixProbes.append(dict(event=action.eventId,error=max(errors)))
     for entry in p.GetReadOnlyResources(rd.ShaderStage.Fragment):
      rid=descriptor_resource(entry.descriptor)
      if rid in textures:materialTextures.add(rid)
    final=(action.eventId,targets[0])
    draws.append(draw)
   c.SetFrameEvent(final[0],True);tex=textures[final[1]];pixels=rgba8_pixels(texture_bytes(c,final[1]),tex.format.Name());write_bmp(str(out/f'replayed-{ordinal}.bmp'),tex.width,tex.height,pixels)
   sampled=[]
   for ix,rid in enumerate(materialTextures):
    t=textures[rid]
    if t.width>2048 or 'UNORM' not in t.format.Name().upper():continue
    try:
     pix=rgba8_pixels(texture_bytes(c,rid),t.format.Name());colors=pix[::max(1,len(pix)//1000)];mean=[sum(p[k] for p in colors)/len(colors) for k in range(4)];sampled.append(dict(resource=str(rid),name=resources.get(rid,''),extent=[t.width,t.height],mean=mean))
     if ix<30:write_bmp(str(out/f'texture-{ix}.bmp'),t.width,t.height,pix)
    except Exception as e:sampled.append(dict(resource=str(rid),error=str(e)))
   if caster is None:continue
   errors=[p['error'] for p in matrixProbes];assert errors and max(errors)<.1,errors
   assert any(d.get('sameShadowMatrix') for d in draws), 'caster/receiver matrix payload mismatch'
   assert len(draws)>100,'missing source material draw payloads'
   summary=dict(meanLuminance=sum((.2126*r+.7152*g+.0722*b)/255 for r,g,b,a in pixels)/len(pixels),nonBlack=sum(max(p[:3])>8 for p in pixels)/len(pixels))
   assert summary['nonBlack']>.8 and .02<summary['meanLuminance']<.95,summary
   reports.append(dict(capture=path,draws=draws,matrixProbes=matrixProbes,textures=sampled,pixels=summary,debug=[m.description for m in c.GetDebugMessages()]))
  finally:c.Shutdown();cap.Shutdown()
  if reports:break
 result=dict(success=bool(reports),frames=reports)
except:result=dict(success=False,frames=reports,error=traceback.format_exc())
(out/'source-replay-report.json').write_text(json.dumps(result,indent=2));os._exit(0 if result['success'] else 1)
