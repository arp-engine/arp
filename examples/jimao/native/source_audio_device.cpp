#include "source_audio_device.h"

#include "core/diagnostics/diagnostic_error.h"

#include <cmath>
#include <emscripten.h>

namespace arp::jimao::native {
namespace {
// clang-format off
EM_JS(unsigned, audioCreate, (unsigned nodes,unsigned buffers,unsigned voices,unsigned sources), {
 try {
  const C=window.AudioContext;
  if(!C)throw Error('JIMAO-AUDIO-WEBAUDIO-UNAVAILABLE');
  const context=new C({latencyHint:'interactive'});
  const registry=Module.jimaoAudioDevices||(Module.jimaoAudioDevices=[]);
  const id=registry.length;registry.push({context,nodes:new Array(nodes),buffers:new Array(buffers),voices:new Array(voices),maxSources:sources,liveSources:0,unlocked:false,error:null});
  return id+1;
 }catch(e){console.error('JIMAO-AUDIO-DEVICE-CREATE',e);return 0;}
});
EM_JS(void, audioDestroy, (unsigned handle), {const d=Module.jimaoAudioDevices[handle-1];if(d){for(const v of d.voices)if(v){v.onended=null;v.stop();v.disconnect();}d.context.close().catch(e=>console.error('JIMAO-AUDIO-CLOSE',e));Module.jimaoAudioDevices[handle-1]=null;}});
EM_JS(int, audioNode, (unsigned handle,unsigned index,unsigned kind), {
 try{const d=Module.jimaoAudioDevices[handle-1],c=d.context;let n;
  switch(kind){case 0:n=c.createGain();break;case 1:n=c.createDynamicsCompressor();break;case 2:n=c.createWaveShaper();break;case 3:n=c.createBiquadFilter();n.type='lowpass';break;case 4:n=c.createConvolver();n.normalize=true;break;case 5:n=c.createPanner();break;default:throw Error('node kind');}
  d.nodes[index]=n;return 1;
 }catch(e){console.error('JIMAO-AUDIO-NODE-CREATE',e);return 0;}
});
EM_JS(void, audioConnect, (unsigned handle,unsigned from,unsigned to), {const d=Module.jimaoAudioDevices[handle-1];d.nodes[from].connect((to>>>0)===4294967295?d.context.destination:d.nodes[to]);});
EM_JS(void, audioDisconnect, (unsigned handle,unsigned node), {Module.jimaoAudioDevices[handle-1].nodes[node].disconnect();});
EM_JS(void, audioParameter, (unsigned handle,unsigned node,unsigned parameter,double value,unsigned automation,double time,double constant), {
 const n=Module.jimaoAudioDevices[handle-1].nodes[node],p=n[['gain','frequency','Q','threshold','knee','ratio','attack','release'][parameter]];
 switch(automation){case 0:p.value=value;break;case 1:p.cancelScheduledValues(time);break;case 2:p.setValueAtTime(value,time);break;case 3:p.setTargetAtTime(value,time,constant);break;case 4:p.linearRampToValueAtTime(value,time);break;default:throw Error('JIMAO-AUDIO-AUTOMATION');}
});
EM_JS(int, audioUpload, (unsigned handle,unsigned index,const float* data,unsigned frames,unsigned channels,unsigned rate), {
 try{const d=Module.jimaoAudioDevices[handle-1],b=d.context.createBuffer(channels,frames,rate),base=data>>>2;
  for(let c=0;c<channels;++c){const target=b.getChannelData(c);for(let f=0;f<frames;++f)target[f]=HEAPF32[base+f*channels+c];}
  d.buffers[index]=b;return 1;
 }catch(e){console.error('JIMAO-AUDIO-PCM-UPLOAD',e);return 0;}
});
EM_JS(void, audioImpulse, (unsigned handle,unsigned node,unsigned buffer), {const d=Module.jimaoAudioDevices[handle-1];d.nodes[node].buffer=d.buffers[buffer];});
EM_JS(void, audioCurve, (unsigned handle,unsigned node,const float* values,unsigned count,int oversample), {const n=Module.jimaoAudioDevices[handle-1].nodes[node];n.curve=HEAPF32.slice(values>>>2,(values>>>2)+count);n.oversample=oversample?'2x':'none';});
EM_JS(void, audioPanner, (unsigned handle,unsigned node,double x,double y,double z,double reference,double rolloff,int hrtf), {
 const p=Module.jimaoAudioDevices[handle-1].nodes[node];p.panningModel=hrtf?'HRTF':'equalpower';p.distanceModel='inverse';p.refDistance=reference;p.rolloffFactor=rolloff;p.maxDistance=400;p.coneInnerAngle=360;p.coneOuterAngle=360;p.coneOuterGain=0;p.positionX.value=x;p.positionY.value=y;p.positionZ.value=z;p.orientationX.value=1;p.orientationY.value=0;p.orientationZ.value=0;
});
EM_JS(void, audioListener, (unsigned handle,const float* values), {
 const p=Module.jimaoAudioDevices[handle-1].context.listener,k=values>>>2;
 const fields=['positionX','positionY','positionZ','forwardX','forwardY','forwardZ','upX','upY','upZ'];for(let i=0;i<9;++i)p[fields[i]].value=HEAPF32[k+i];
});
EM_JS(int, audioPlay, (unsigned handle,unsigned slot,unsigned buffer,unsigned destination,double start,double pitch,int loop,double offset), {
 const d=Module.jimaoAudioDevices[handle-1];if(d.liveSources>=d.maxSources)return 0;
 let s;try{s=d.context.createBufferSource();s.buffer=d.buffers[buffer];s.playbackRate.value=pitch;s.loop=!!loop;s.loopStart=0;s.loopEnd=s.buffer.duration;s.connect(d.nodes[destination]);
 s.start(start,offset);++d.liveSources;s.onended=()=>{s.disconnect();--d.liveSources;if(d.voices[slot]===s)d.voices[slot]=null;};d.voices[slot]=s;return 1;
 }catch(e){if(s)s.disconnect();d.error='JIMAO-AUDIO-SOURCE-CREATE:'+e;console.error(d.error);return 0;}
});
EM_JS(void, audioStop, (unsigned handle,unsigned slot,double when), {const s=Module.jimaoAudioDevices[handle-1].voices[slot];if(s)s.stop(when);});
EM_JS(void, audioPitch, (unsigned handle,unsigned slot,double value), {const s=Module.jimaoAudioDevices[handle-1].voices[slot];if(s)s.playbackRate.value=value;});
EM_JS(void, audioResume, (unsigned handle), {const d=Module.jimaoAudioDevices[handle-1];d.unlocked=true;if(d.context.state!=='running'&&d.context.state!=='closed')d.context.resume().catch(e=>{d.error='JIMAO-AUDIO-RESUME:'+e;console.error(d.error);});});
EM_JS(void, audioVisibility, (unsigned handle,int visible), {const d=Module.jimaoAudioDevices[handle-1];if(!visible)d.context.suspend().catch(e=>{d.error='JIMAO-AUDIO-SUSPEND:'+e;console.error(d.error);});else if(d.unlocked)d.context.resume().catch(e=>{d.error='JIMAO-AUDIO-RESUME:'+e;console.error(d.error);});});
EM_JS(int, audioRunning, (unsigned handle), {const d=Module.jimaoAudioDevices[handle-1];if(d.error)throw Error(d.error);return d.context.state==='running';});
EM_JS(double, audioTime, (unsigned handle), {return Module.jimaoAudioDevices[handle-1].context.currentTime;});
EM_JS(unsigned, audioRate, (unsigned handle), {return Module.jimaoAudioDevices[handle-1].context.sampleRate;});
// clang-format on

void require(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}

bool finite(core::Vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
} // namespace

SourceAudioDevice::SourceAudioDevice(SourceAudioDeviceBudget budget) : budget_(budget)
{
    require(budget.nodes && budget.buffers && budget.voices && budget.liveSources >= budget.voices
            && budget.pcmSamples,
        "JIMAO-AUDIO-DEVICE-BUDGET");
    nodeKinds_.reserve(budget.nodes);
    bufferMetadata_.reserve(budget.buffers);
    handle_ = audioCreate(budget.nodes, budget.buffers, budget.voices, budget.liveSources);
    require(handle_, "JIMAO-AUDIO-DEVICE-CREATE");
}

SourceAudioDevice::~SourceAudioDevice()
{
    if (handle_)
        audioDestroy(handle_);
}

void SourceAudioDevice::requireNode(unsigned node) const
{
    require(node < nodes_, "JIMAO-AUDIO-NODE-HANDLE");
}

void SourceAudioDevice::requireKind(unsigned node, SourceAudioNodeKind kind) const
{
    requireNode(node);
    require(nodeKinds_[node] == kind, "JIMAO-AUDIO-NODE-KIND");
}

unsigned SourceAudioDevice::node(SourceAudioNodeKind kind)
{
    require(nodes_ < budget_.nodes && unsigned(kind) <= unsigned(SourceAudioNodeKind::Panner),
        "JIMAO-AUDIO-NODE-BUDGET");
    require(audioNode(handle_, nodes_, unsigned(kind)), "JIMAO-AUDIO-NODE-CREATE");
    nodeKinds_.push_back(kind);
    return nodes_++;
}

void SourceAudioDevice::connect(unsigned from, unsigned to)
{
    requireNode(from);
    requireNode(to);
    audioConnect(handle_, from, to);
}

void SourceAudioDevice::disconnect(unsigned node)
{
    requireNode(node);
    audioDisconnect(handle_, node);
}

void SourceAudioDevice::output(unsigned from)
{
    requireNode(from);
    audioConnect(handle_, from, UINT32_MAX);
}

void SourceAudioDevice::parameter(unsigned node,
    SourceAudioParameter parameter,
    double value,
    SourceAudioAutomation automation,
    double time,
    double constant)
{
    requireNode(node);
    require(unsigned(parameter) <= unsigned(SourceAudioParameter::Release)
            && unsigned(automation) <= unsigned(SourceAudioAutomation::Linear)
            && std::isfinite(value) && std::isfinite(time) && time >= 0 && std::isfinite(constant)
            && (automation != SourceAudioAutomation::Target || constant > 0),
        "JIMAO-AUDIO-PARAMETER-CONTRACT");
    const auto kind = nodeKinds_[node];
    const bool valid =
        (kind == SourceAudioNodeKind::Gain && parameter == SourceAudioParameter::Gain)
        || (kind == SourceAudioNodeKind::LowPass
            && (parameter == SourceAudioParameter::Frequency
                || parameter == SourceAudioParameter::Quality))
        || (kind == SourceAudioNodeKind::Compressor
            && parameter >= SourceAudioParameter::Threshold);
    require(valid, "JIMAO-AUDIO-PARAMETER-BINDING");
    audioParameter(handle_, node, unsigned(parameter), value, unsigned(automation), time, constant);
}

unsigned SourceAudioDevice::upload(const SourceSynthesizedSound& sound)
{
    require(buffers_ < budget_.buffers && sound.channels >= 1 && sound.channels <= 2
            && sound.frames() && sound.sampleRate
            && sound.samples.size() <= budget_.pcmSamples - samples_,
        "JIMAO-AUDIO-PCM-BUDGET");
    for (float value : sound.samples)
        require(std::isfinite(value), "JIMAO-AUDIO-NONFINITE-PCM");
    require(audioUpload(handle_,
                buffers_,
                sound.samples.data(),
                unsigned(sound.frames()),
                sound.channels,
                sound.sampleRate),
        "JIMAO-AUDIO-PCM-UPLOAD");
    samples_ += sound.samples.size();
    bufferMetadata_.push_back({unsigned(sound.frames()), sound.channels, sound.sampleRate});
    return buffers_++;
}

void SourceAudioDevice::impulse(unsigned node, unsigned buffer)
{
    requireKind(node, SourceAudioNodeKind::Convolver);
    require(buffer < buffers_, "JIMAO-AUDIO-BUFFER-HANDLE");
    audioImpulse(handle_, node, buffer);
}

void SourceAudioDevice::curve(unsigned node, std::span<const float> values, bool oversample)
{
    requireKind(node, SourceAudioNodeKind::Shaper);
    require(values.size() >= 2, "JIMAO-AUDIO-CURVE");
    for (float v : values)
        require(std::isfinite(v), "JIMAO-AUDIO-CURVE");
    audioCurve(handle_, node, values.data(), unsigned(values.size()), oversample);
}

void SourceAudioDevice::panner(unsigned node, core::Vec3 p, double ref, double roll, bool hrtf)
{
    requireKind(node, SourceAudioNodeKind::Panner);
    require(finite(p) && std::isfinite(ref) && ref > 0 && std::isfinite(roll) && roll >= 0,
        "JIMAO-AUDIO-PANNER");
    audioPanner(handle_, node, p.x, p.y, p.z, ref, roll, hrtf);
}

void SourceAudioDevice::listener(core::Vec3 p, core::Vec3 f, core::Vec3 up)
{
    require(finite(p) && finite(f) && finite(up) && core::length(f) > 0 && core::length(up) > 0,
        "JIMAO-AUDIO-LISTENER");
    const float values[] = {p.x, p.y, p.z, f.x, f.y, f.z, up.x, up.y, up.z};
    audioListener(handle_, values);
}

void SourceAudioDevice::play(unsigned slot,
    unsigned buffer,
    unsigned destination,
    double start,
    double rate,
    bool loop,
    double offset)
{
    requireNode(destination);
    require(slot < budget_.voices && buffer < buffers_ && std::isfinite(start) && start >= 0
            && std::isfinite(rate) && rate >= .25 && rate <= 4 && std::isfinite(offset)
            && offset >= 0,
        "JIMAO-AUDIO-PLAY-CONTRACT");
    require(offset < double(bufferMetadata_[buffer].frames) / bufferMetadata_[buffer].rate,
        "JIMAO-AUDIO-PLAY-OFFSET");
    require(audioPlay(handle_, slot, buffer, destination, start, rate, loop, offset),
        "JIMAO-AUDIO-LIVE-SOURCE-BUDGET");
}

void SourceAudioDevice::stop(unsigned slot, double when)
{
    require(slot < budget_.voices && std::isfinite(when) && when >= 0, "JIMAO-AUDIO-STOP-CONTRACT");
    audioStop(handle_, slot, when);
}

void SourceAudioDevice::pitch(unsigned slot, double rate)
{
    require(slot < budget_.voices && std::isfinite(rate) && rate >= .25 && rate <= 4,
        "JIMAO-AUDIO-PITCH-CONTRACT");
    audioPitch(handle_, slot, rate);
}

void SourceAudioDevice::resume()
{
    audioResume(handle_);
}

void SourceAudioDevice::visibility(bool visible)
{
    audioVisibility(handle_, visible);
}

bool SourceAudioDevice::running() const
{
    return audioRunning(handle_);
}

double SourceAudioDevice::time() const
{
    return audioTime(handle_);
}

unsigned SourceAudioDevice::sampleRate() const
{
    return audioRate(handle_);
}
} // namespace arp::jimao::native
