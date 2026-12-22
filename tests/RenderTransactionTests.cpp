#include "../Source/Audio/Synthesis/RenderTransaction.h"
#include "TestAssert.h"
#include <array>
#include <cstring>
#include <iostream>

int main() {
  using namespace RenderTransaction;
  std::array<std::array<float,128>,2> dry{},output{};
  for (int c=0;c<2;++c) for (int i=0;i<128;++i) dry[c][i]=float(i+c)/173.0f;
  dry[0][10]=-0.0f; output=dry;
  auto make=[&] {
    int copied=0;
    Stage stage({{80,89},{-10,1},{12,22},{4,16},{145,159}},128,2,
      [&](int c,int a,int b,float* to){std::copy_n(dry[c].data()+a,b-a,to);copied+=b-a;});
    CHECK(copied==2*(9+1+18)); return stage;
  };
  auto apply=[&](Stage& s) {s.seal(); s.publish([&](int c,int a,int b,const float* src){
    std::copy_n(src,b-a,output[c].data()+a);});};
  auto edited=[&](float delta){
    auto s=make(); for(int c=0;c<2;++c){
      auto* pcm=s.wet(c,8,18); const auto* source=s.dry(c,8,18);
      for(int i=0;i<10;++i) pcm[i]=splice(source[i],source[i]+delta,float(i)/9.0f);
    }
    s.mark(8,18); return s;
  };
  auto denied=make(); int callbacks=0;
  CHECK(!denied.publish([&](int,int,int,const float*){++callbacks;}));
  bool rejected=false;
  try {(void)denied.wet(0,18,82);}catch(const InvalidWindow&){rejected=true;} CHECK(rejected);
  rejected=false;
  try {(void)denied.dry(2,10,11);}catch(const InvalidWindow&){rejected=true;} CHECK(rejected);
  denied.mark(8,12);denied.mark(18,82);CHECK(!denied.seal());
  CHECK(!denied.publish([&](int,int,int,const float*){++callbacks;}));CHECK(callbacks==0);
  Stage empty({},0,0,[](int,int,int,float*){CHECK(false);});CHECK(empty.seal());
  CHECK(empty.publish([&](int,int,int,const float*){++callbacks;}));CHECK(callbacks==0);
  rejected=false;try{(void)empty.dry(0,0,1);}catch(const InvalidWindow&){rejected=true;}CHECK(rejected);
  auto obsolete=edited(0.8f); obsolete.seal(); CHECK(output==dry); // Discard without publication.
  auto first=edited(0.3f); apply(first); const auto reference=output;
  for(int i=0;i<20;++i){auto again=edited(0.3f); apply(again);CHECK(output==reference);}
  auto b=edited(-0.7f);apply(b);CHECK(output!=reference);auto a=edited(0.3f);apply(a);
  CHECK(std::memcmp(output.data(),reference.data(),sizeof output)==0);
  for(int c=0;c<2;++c) for(int i=0;i<128;++i)
    if(i<8||i>=18) CHECK(std::memcmp(&output[c][i],&dry[c][i],sizeof(float))==0);
  auto reset=make();reset.mark(8,18);apply(reset);
  CHECK(std::memcmp(output.data(),dry.data(),sizeof output)==0);
  std::cout<<"Sparse transaction boundaries, discard, replay, restore: PASS\n";
}
