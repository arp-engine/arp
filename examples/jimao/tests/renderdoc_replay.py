"""Replay Dawn D3D12: pass coverage, shadow payload, CPU-to-Slang matrix numerics, pixels."""
import json, math, os, struct, sys, traceback
from pathlib import Path
import renderdoc as rd
out=Path(os.environ['ARP_JIMAO_EVIDENCE']);root=Path(json.loads((out/'config.json').read_text())['root'])
sys.path.insert(0,str(root/'tests/tools'))
from analyze_ui_text_renderdoc import flatten,descriptor_resource,texture_bytes,rgba8_pixels,write_bmp
reports=[];skipped=[]
try:
 for ordinal,path in enumerate(json.loads((out/'captures.json').read_text())):
  cap=rd.OpenCaptureFile();opened=cap.OpenFile(path,'',None)
  if opened.code!=rd.ResultCode.Succeeded:raise RuntimeError(str(opened))
  status,c=cap.OpenCapture(rd.ReplayOptions(),None)
  if status.code!=rd.ResultCode.Succeeded:raise RuntimeError(str(status))
  try:
   api=str(c.GetAPIProperties().pipelineType)
   if c.GetAPIProperties().pipelineType!=rd.GraphicsAPI.D3D12:skipped.append(dict(path=path,api=api));continue
   textures={t.resourceId:t for t in c.GetTextures()};draws=[];final=None;matrix_probes=[];shadow_id=None;caster_matrix=None;receivers=0
   for action in flatten(c.GetRootActions()):
    if not action.flags&rd.ActionFlags.Drawcall:continue
    c.SetFrameEvent(action.eventId,True);p=c.GetPipelineState();targets=[descriptor_resource(t) for t in p.GetOutputTargets()]
    targets=[t for t in targets if t in textures]
    if not targets:continue
    tex=textures[targets[0]];extent=[tex.width,tex.height]
    if extent not in ([1024,1024],[1280,720]):continue
    streams=[b for b in p.GetVBuffers() if b.resourceId!=rd.ResourceId.Null()]
    blocks=p.GetConstantBlocks(rd.ShaderStage.Vertex)
    draw=dict(event=action.eventId,vertices=action.numIndices,extent=extent,strides=[b.byteStride for b in streams],hasDepth=descriptor_resource(p.GetDepthTarget())!=rd.ResourceId.Null())
    if streams and streams[0].byteStride==40 and action.numIndices>0 and blocks:
     d=blocks[0].descriptor;raw=bytes(c.GetBufferData(d.resource,d.byteOffset,min(d.byteSize,160)))
     # Native constant-buffer allocations are rounded to 256. The first matrix is always 64 bytes.
     matrix=struct.unpack_from('<16f',raw)
     if extent==[1024,1024]:
      if caster_matrix is not None:assert raw[:64]==caster_matrix
      caster_matrix=raw[:64]
     elif len(raw)>=160 and struct.unpack_from('<f',raw,152)[0]>.5:
      assert raw[64:128]==caster_matrix,'JIMAO-CASTER-RECEIVER-MATRIX-MISMATCH'
      receivers+=1
     vertex=bytes(c.GetBufferData(streams[0].resourceId,streams[0].byteOffset,40*min(12,action.numIndices)))
     post=c.GetPostVSData(0,0,rd.MeshDataStage.VSOut)
     values=bytes(c.GetBufferData(post.vertexResourceId,post.vertexByteOffset,post.vertexByteStride*min(12,post.numIndices)))
     errors=[]
     for index in range(min(12,action.numIndices,post.numIndices)):
      v=struct.unpack_from('<3f',vertex,index*40)+(1,)
      expected=[sum(matrix[row*4+k]*v[k] for k in range(4)) for row in range(4)]
      actual=struct.unpack_from('<4f',values,index*post.vertexByteStride)
      assert all(math.isfinite(x) for x in actual)
      error=max(abs(x-y) for x,y in zip(expected,actual));errors.append(error)
      assert error<.002,'JIMAO-MATRIX-MAPPING '+repr((expected,actual,error))
     matrix_probes.append(dict(event=action.eventId,vertices=len(errors),maximumError=max(errors)))
    if extent==[1024,1024]:shadow_id=targets[0]
    if extent==[1280,720]:final=(action.eventId,targets[0])
    draws.append(draw)
   shadow=[d for d in draws if d['extent']==[1024,1024]];world=[d for d in draws if d['extent']==[1280,720] and d['vertices']>10000]
   assert len(shadow)==2 and len(world)>=2 and len(matrix_probes)>=5,draws
   assert shadow[0]['vertices']==world[0]['vertices']
   assert receivers==2,'JIMAO-SHADOW-RECEIVER-COVERAGE'
   assert all(d['hasDepth'] for d in shadow+world)
   c.SetFrameEvent(final[0],True);tex=textures[final[1]];pixels=rgba8_pixels(texture_bytes(c,final[1]),tex.format.Name())
   assert len(set(pixels[::97]))>60
   luminance=sum(.2126*r+.7152*g+.0722*b for r,g,b,a in pixels[::83])/len(pixels[::83])/255
   assert .08<luminance<.95,luminance
   write_bmp(str(out/('replayed-'+str(ordinal)+'.bmp')),tex.width,tex.height,pixels)
   shadow_tex=textures[shadow_id];shadow_pixels=rgba8_pixels(texture_bytes(c,shadow_id),shadow_tex.format.Name())
   assert len(set(shadow_pixels[::31]))>20
   write_bmp(str(out/('shadow-'+str(ordinal)+'.bmp')),shadow_tex.width,shadow_tex.height,shadow_pixels)
   errors=[m.description for m in c.GetDebugMessages() if m.severity in (rd.MessageSeverity.High,rd.MessageSeverity.Medium)]
   assert not errors,errors
   reports.append(dict(capture=path,api=api,draws=draws,matrixProbes=matrix_probes,shadowReceiverMatricesExact=receivers,luminance=luminance,replayErrors=errors))
  finally:c.Shutdown();cap.Shutdown()
 assert reports,'JIMAO-NO-DAWN-CAPTURE '+repr(skipped)
 result=dict(success=True,frames=reports,skipped=skipped,productionReady=False)
except:result=dict(success=False,frames=reports,skipped=skipped,error=traceback.format_exc())
(out/'replay-report.json').write_text(json.dumps(result,indent=2));os._exit(0 if result['success'] else 1)
