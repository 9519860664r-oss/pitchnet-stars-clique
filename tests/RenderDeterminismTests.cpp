#include "../Source/Audio/EditorController.h"
#include "../Source/Audio/Synthesis/PitchDrawSplices.h"
#include "../Source/Utils/MelSpectrogram.h"
#include "../Source/Utils/Constants.h"
#include "TestAssert.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <vector>

namespace {
using PCM = std::vector<std::vector<float>>;
template<class F> void pump(F done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(12);
  while (!done() && std::chrono::steady_clock::now() < end)
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
  CHECK(done());
}
PCM copyPCM(const juce::AudioBuffer<float>& b) {
  PCM out;
  for (int c=0; c<b.getNumChannels(); ++c) {
    const auto* p=b.getReadPointer(c); out.emplace_back(p,p+b.getNumSamples());
  }
  return out;
}
void equal(const PCM& a,const PCM& b, const char* label) {
  CHECK(a.size()==b.size());
  for (size_t c=0;c<a.size();++c) {
    CHECK(a[c].size()==b[c].size());
    if (std::memcmp(a[c].data(),b[c].data(),a[c].size()*sizeof(float))!=0) {
      for (size_t s=0;s<a[c].size();++s)
        if (std::memcmp(&a[c][s],&b[c][s],sizeof(float))!=0) {
          std::cerr<<label<<": first mismatch ch "<<c<<", sample "<<s<<" ("<<a[c][s]<<" vs "<<b[c][s]<<")\n";
          break;
        }
      CHECK(false);
    }
  }
}
struct Fixture {
  EditorController controller{false};
  Project& p = *controller.getProject();
  std::atomic<bool> pending{false};
  std::vector<int> completed;
  explicit Fixture(bool adjacent=true) {
    constexpr int n=112;
    auto& a=p.getAudioData();
    a.sampleRate=SAMPLE_RATE;
    a.waveform.setSize(2,n*HOP_SIZE);
    for(int i=0;i<n*HOP_SIZE;++i){
      const float phase = static_cast<float>(juce::MathConstants<double>::twoPi*220.0*i/SAMPLE_RATE);
      const float signal = 0.48f*std::sin(phase)+0.13f*std::sin(2.0f*phase+0.22f);
      a.waveform.setSample(0,i,signal);
      a.waveform.setSample(1,i,0.62f*signal+0.051f*std::sin(phase*3.0f+0.33f));
    }
    a.originalWaveform.makeCopyOf(a.waveform);
    a.f0.assign(n,220.0f); a.rawF0=a.denseF0=a.f0;
    a.voicedMask.assign(n,true); a.basePitch.assign(n,57.0f); a.deltaPitch.assign(n,0.0f);
    a.melSpectrogram.assign(n,std::vector<float>(1,0.0f));
    p.addNote(Note(22,47,57.0f)); p.addNote(Note(adjacent?47:59,84,57.0f)); p.clearAllDirty();
  }
  void edit(size_t id, float offset) {
    auto& note=p.getNotes()[id];
    note.setPitchOffset(offset); note.setDirty(true); note.setSynthDirty(true);
    auto& base=p.getAudioData().basePitch;
    std::fill(base.begin()+note.getStartFrame(),base.begin()+note.getEndFrame(),57.0f+offset);
    p.markNoteEditDirtyRange(note.getStartFrame(),note.getEndFrame());
  }
  void submit(int id,std::shared_ptr<PitchDrawSplices> preview={}){
    controller.resynthesizeIncrementalAsync(p,{},[this,id](bool ok){CHECK(ok);completed.push_back(id);},pending,true,{},std::move(preview));
  }
  void wait(int id){pump([&]{return !completed.empty() && completed.back()==id;});}
  PCM audio(){return copyPCM(p.getAudioData().waveform);}
};
// A gesture must splice against its initial composite, including the border of
// a previously tuned neighbour, not against the last preview or plain source.
void drawPreviewPreservesBaseline() {
  Fixture f; f.edit(0,2); f.submit(1); f.wait(1); const auto before=f.audio();
  auto gesture=std::make_shared<PitchDrawSplices>(&f.p);
  f.edit(1,-2); f.submit(2,gesture); f.wait(2); const auto expect=f.audio();
  f.edit(1,-3); f.submit(3,gesture); f.wait(3);
  f.edit(1,-2); f.submit(4,gesture); f.wait(4); equal(expect,f.audio(),"repeat stroke on previous composite");
  for(size_t c=0; c<expect.size(); ++c) for(int i=0; i<112*HOP_SIZE; ++i)
    if(i<47*HOP_SIZE-640 || i>=84*HOP_SIZE+640)
      CHECK(std::memcmp(&before[c][i],&expect[c][i],sizeof(float))==0);
}
void run(bool adjacent) {
  std::cout << (adjacent ? "adjacent" : "separated") << " commits" << std::endl;
  Fixture cold(adjacent); cold.edit(0,2.0f); cold.edit(1,-2.0f); cold.submit(1); cold.wait(1);
  const PCM final=cold.audio(); const PCM dry=copyPCM(cold.p.getAudioData().originalWaveform);
  // Neither a false no-op nor an all-track overwrite passes.
  CHECK(std::memcmp(&dry[0][31*HOP_SIZE],&final[0][31*HOP_SIZE],5*HOP_SIZE*sizeof(float))!=0);
  for (int c=0;c<2;++c) for (int i=0; i<112*HOP_SIZE; ++i) {
    CHECK(std::isfinite(final[c][i]));
    if (i < 22*HOP_SIZE-640 || i >= 84*HOP_SIZE+640 ||
        (!adjacent && i >= 47*HOP_SIZE+640 && i < 59*HOP_SIZE-640))
      CHECK(std::memcmp(&final[c][i],&dry[c][i],sizeof(float))==0);
  }
  Fixture slow(adjacent); slow.edit(0,2); slow.submit(1); slow.wait(1);
  const PCM a=slow.audio();
  for(int r=0;r<20;++r){slow.edit(0,2);slow.submit(10+r);slow.wait(10+r);equal(a,slow.audio(),"repeat A");}
  slow.edit(0,-3); slow.submit(50); slow.wait(50); slow.edit(0,2); slow.submit(51); slow.wait(51);
  equal(a,slow.audio(),"A->B->A");
  slow.edit(1,-2); slow.submit(52); slow.wait(52); equal(final,slow.audio(),"cold vs serial");
  slow.edit(0,0); slow.submit(53); slow.wait(53);
  Fixture onlyB(adjacent); onlyB.edit(1,-2); onlyB.submit(1); onlyB.wait(1);
  equal(onlyB.audio(),slow.audio(),"reset A next to B");
  Fixture unvoiced(adjacent); unvoiced.edit(0,2); unvoiced.submit(1); unvoiced.wait(1);
  auto& voiced=unvoiced.p.getAudioData().voicedMask;
  std::fill(voiced.begin(),voiced.end(),false);
  unvoiced.edit(0,2); unvoiced.submit(2); unvoiced.wait(2);
  equal(dry,unvoiced.audio(),"dry after voiced edit");
  // Race at the publication boundary, not at a probabilistic sleep offset.
  Fixture fast(adjacent);
  std::mutex lock; std::condition_variable release; bool proceed=false;
  std::atomic<bool> paused{false};
  fast.controller.getIncrementalSynth()->setBeforePublishForTesting([&]{
    paused.store(true);
    std::unique_lock<std::mutex> lk(lock);
    CHECK(release.wait_for(lk,std::chrono::seconds(12),[&]{return proceed;}));
  });
  fast.edit(0,2); fast.submit(1); pump([&]{return paused.load();});
  equal(dry,fast.audio(),"before publish");
  fast.controller.getIncrementalSynth()->setBeforePublishForTesting({});
  fast.edit(1,-2); fast.submit(2);
  CHECK(fast.pending.load() && fast.completed.empty() && fast.p.getNotes()[0].isDirty());
  {std::lock_guard<std::mutex> lk(lock); proceed=true;} release.notify_one();
  fast.wait(2); CHECK(fast.completed==std::vector<int>{2});
  equal(final,fast.audio(),"cold vs superseded");
}
// Optional: --ai-cpu path/to/pc_nsf_hifigan.onnx (never fetches a model).
void runAiCpu(const char* modelPath) {
  Fixture f;
  auto* v=f.controller.getVocoder();
  v->setExecutionDevice("CPU");
  CHECK(v->loadModel(juce::File(juce::String::fromUTF8(modelPath))));
  std::cout<<"Device="<<v->getExecutionDevice()<<" mels="<<v->getNumMels()<<std::endl;
  auto& d=f.p.getAudioData();
  MelSpectrogram mel(SAMPLE_RATE,N_FFT,HOP_SIZE,NUM_MELS,FMIN,FMAX);
  d.melSpectrogram = mel.compute(d.waveform.getReadPointer(0),d.waveform.getNumSamples());
  d.melSpectrogram.resize(d.f0.size());
  const auto dry=f.audio();
  f.edit(0,2); f.submit(1); f.wait(1);
  const auto a=f.audio();
  CHECK(std::memcmp(&dry[0][31*HOP_SIZE],&a[0][31*HOP_SIZE],5*HOP_SIZE*sizeof(float))!=0);
  for(int c=0; c<2;++c) for(int i=0;i<112*HOP_SIZE;++i) {
    CHECK(std::isfinite(a[c][i]));
    if(i<22*HOP_SIZE-640 || i>=47*HOP_SIZE+640)
      CHECK(std::memcmp(&dry[c][i],&a[c][i],sizeof(float))==0);
  }
  for(int i=0;i<3;++i){f.edit(0,2);f.submit(10+i);f.wait(10+i);equal(a,f.audio(),"AI repeat");}
  f.edit(0,-2);f.submit(20);f.wait(20);f.edit(0,2);f.submit(21);f.wait(21);equal(a,f.audio(),"AI A-B-A");
  f.edit(0,0);f.submit(22);f.wait(22);equal(dry,f.audio(),"AI reset");
  std::cout<<"CPU AI stepped/repeat/A-B-A/dry PASS"<<std::endl;
}

}
int main(int argc,char**argv){
  juce::ScopedJuceInitialiser_GUI init;
  const auto previous=preferredSynthesisEngine();
  if (argc==3 && std::strcmp(argv[1],"--ai-cpu")==0) {
    setPreferredSynthesisEngine(SynthesisEngineType::Vocoder);
    runAiCpu(argv[2]); setPreferredSynthesisEngine(previous); return 0;
  }
  CHECK(argc==1);
  setPreferredSynthesisEngine(SynthesisEngineType::Psola);
  run(false);run(true);drawPreviewPreservesBaseline();
  setPreferredSynthesisEngine(previous);
  std::cout<<"PCM determinism and supersession passed\n";
}
