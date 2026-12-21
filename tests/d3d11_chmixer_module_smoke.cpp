// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"
#include "captraw/chmixer.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
namespace {
int checks=0,failures=0;
#define CHECK(x) do{++checks;if(!(x)){++failures;std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
void putI32(std::uint8_t*p,std::int32_t v){const std::uint32_t b=static_cast<std::uint32_t>(v);for(int i=0;i<4;++i)p[i]=static_cast<std::uint8_t>(b>>(8*i));}
captraw_buffer_view view(float*d){captraw_buffer_view v={};v.data=d;v.size_bytes=12u*4u;v.width=3;v.height=1;v.row_stride_bytes=12u*4u;v.format=CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;return v;}
captraw_buffer_view viewRect(float*d,int w,int h,int strideFloats){captraw_buffer_view v={};v.data=d;v.size_bytes=static_cast<std::uint64_t>(strideFloats)*h*4u;v.width=w;v.height=h;v.row_stride_bytes=static_cast<std::uint64_t>(strideFloats)*4u;v.format=CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;return v;}
void putF32(std::uint8_t*p,float v){std::uint32_t b=0;std::memcpy(&b,&v,4);for(int i=0;i<4;++i)p[i]=static_cast<std::uint8_t>(b>>(8*i));}
std::int32_t cancelNow(void*){return 1;}
std::int32_t cancelSecond(void*d){return ++*static_cast<int*>(d)==2?1:0;}
}
int main(int argc,char**argv){
 if(argc!=2)return 2;
 const captraw_module_identity id{"captraw.modules.chmixer.d3d11",{1,0,0}};
 captraw_module_handle*h=nullptr;
 CHECK(captraw_module_load(argv[1],&id,&h)==CAPTRAW_MODULE_LOAD_OK&&h);if(!h)return 1;
 const captraw_module_descriptor*d=captraw_module_handle_descriptor(h);
 CHECK(d&&d->manifest.backend_mask==CAPTRAW_BACKEND_FLAG_D3D11);
 const captraw_operator_descriptor&op=d->operators[0];
 CHECK(captraw_operator_descriptor_validate(&op)==CAPTRAW_OK);
 CHECK(op.backend==CAPTRAW_BACKEND_D3D11&&std::strcmp(op.id,"captraw.chmixer")==0);
 const float input[12]={1,2,3, -4,2,0.5f, 1,-2,3, 701,702,703};
 const float sentinel=54321.0f;
 std::vector<float> out(12,sentinel);
 captraw_buffer_view iv=view(const_cast<float*>(input)),ov=view(out.data());
 captraw_execute_request req={};req.input=&iv;req.output=&ov;req.input_roi={0,0,3,1};req.output_roi={0,0,3,1};
 std::uint8_t p40[40]={};putI32(p40,0);
 const int coeff[9]={500,250,250, 250,500,250, 250,250,500};
 for(int i=0;i<9;++i)putI32(p40+4+i*4,coeff[i]);
 req.params=p40;req.params_size=40;
 CHECK(op.execute(op.state,&req)==CAPTRAW_OK);
 const float expected[9]={1.75f,2.0f,2.25f, 0.0f,0.125f,0.0f, 0.75f,0.0f,1.25f};
 for(int i=0;i<9;++i)CHECK(out[i]==expected[i]);
 for(int i=9;i<12;++i)CHECK(out[i]==sentinel);
 out.assign(12,sentinel);req.params=nullptr;req.params_size=0;
 CHECK(op.execute(op.state,&req)==CAPTRAW_OK);
 const float identity[9]={1,2,3, 0,2,0.5f, 1,0,3};
 for(int i=0;i<9;++i)CHECK(out[i]==identity[i]);
 for(int i=9;i<12;++i)CHECK(out[i]==sentinel);
 out.assign(12,sentinel);req.params=p40;req.params_size=40;
 putI32(p40,1);
 CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_INVALID_ARGUMENT&&out[0]==sentinel);
 putI32(p40,0);req.params_size=41;
 CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_INVALID_ARGUMENT&&out[0]==sentinel);
 putI32(p40+4,5001);req.params_size=40;
 CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_INVALID_ARGUMENT&&out[0]==sentinel);
 std::uint8_t p64[64]={};putI32(p64,1);
 captraw::chmixer::Matrix3f rgbToXyz{};
 for(int r=0;r<3;++r)for(int c=0;c<3;++c){float v=r==c?1.0f:0.0f;rgbToXyz.m[r][c]=v;putF32(p64+4+(r*3+c)*4,v);}
 out.assign(12,sentinel);req.params=p64;req.params_size=64;
 CHECK(op.execute(op.state,&req)==CAPTRAW_OK);
 captraw::chmixer::ChannelMixerParams cp{};cp.mode=captraw::chmixer::ChannelMixerMode::PrimariesChroma;
 captraw::chmixer::Matrix3f expectedMatrix{};
 CHECK(captraw::chmixer::buildChannelMixerMatrix(rgbToXyz,cp,expectedMatrix)==captraw::chmixer::ChannelMixerStatus::Ok);
 for(int i=0;i<3;++i){float r=input[i*3],g=input[i*3+1],b=input[i*3+2];
  captraw::chmixer::applyChannelMixerRgb(expectedMatrix,r,g,b);
  CHECK(std::fabs(out[i*3]-r)<=1e-4f*(1.0f+std::fabs(r)));
  CHECK(std::fabs(out[i*3+1]-g)<=1e-4f*(1.0f+std::fabs(g)));
  CHECK(std::fabs(out[i*3+2]-b)<=1e-4f*(1.0f+std::fabs(b)));
 }
 for(int i=9;i<12;++i)CHECK(out[i]==sentinel);
 out.assign(12,sentinel);putI32(p64+40,101);
 CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_INVALID_ARGUMENT&&out[0]==sentinel);
 out.assign(12,sentinel);req.params=p40;req.params_size=40;
 putI32(p40+4,500);
 captraw_cancel_token token={nullptr,&cancelNow};req.cancel=&token;
 CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_CANCELLED&&out[0]==sentinel);req.cancel=nullptr;
 putI32(p40,0);putI32(p40+4,500);
 {
  const int W=4,H=2,S=W*3+3;std::vector<float> roiIn(static_cast<std::size_t>(S)*H,999.0f),roiOut(static_cast<std::size_t>(S)*H,sentinel);
  captraw::chmixer::ChannelMixerParams refParams{};refParams.mode=captraw::chmixer::ChannelMixerMode::RgbMatrix;
  const int refCoeff[9]={500,250,250,250,500,250,250,250,500};
  for(int i=0;i<3;++i){refParams.red[i]=refCoeff[i];refParams.green[i]=refCoeff[3+i];refParams.blue[i]=refCoeff[6+i];}
  captraw::chmixer::Matrix3f refMatrix{};
  CHECK(captraw::chmixer::buildChannelMixerMatrix(captraw::chmixer::Matrix3f{},refParams,refMatrix)==captraw::chmixer::ChannelMixerStatus::Ok);
  for(int y=0;y<H;++y)for(int x=0;x<W;++x){const int b=y*S+x*3;roiIn[b]=static_cast<float>(x+y-2);roiIn[b+1]=static_cast<float>(3-x+y);roiIn[b+2]=static_cast<float>((x==3?-7:x-y));}
  captraw_buffer_view iv2=viewRect(roiIn.data(),W,H,S),ov2=viewRect(roiOut.data(),W,H,S);
  req.input=&iv2;req.output=&ov2;req.input_roi={1,0,2,2};req.output_roi={1,0,2,2};req.params=p40;req.params_size=40;
  CHECK(op.execute(op.state,&req)==CAPTRAW_OK);
  for(int y=0;y<H;++y)for(int x=0;x<W;++x){const int b=y*S+x*3;if(x>=1&&x<=2){float r=roiIn[b],g=roiIn[b+1],bl=roiIn[b+2];captraw::chmixer::applyChannelMixerRgb(refMatrix,r,g,bl);CHECK(roiOut[b]==r);CHECK(roiOut[b+1]==g);CHECK(roiOut[b+2]==bl);}else{CHECK(roiOut[b]==sentinel);CHECK(roiOut[b+1]==sentinel);CHECK(roiOut[b+2]==sentinel);}}
  std::vector<float> inplace=roiIn;captraw_buffer_view ip=viewRect(inplace.data(),W,H,S);req.input=&ip;req.output=&ip;req.input_roi={0,0,W,H};req.output_roi={0,0,W,H};
  CHECK(op.execute(op.state,&req)==CAPTRAW_OK);
  for(int y=0;y<H;++y)for(int x=0;x<W;++x){const int b=y*S+x*3;float r=roiIn[b],g=roiIn[b+1],bl=roiIn[b+2];captraw::chmixer::applyChannelMixerRgb(refMatrix,r,g,bl);CHECK(inplace[b]==r);CHECK(inplace[b+1]==g);CHECK(inplace[b+2]==bl);}
  std::fill(roiOut.begin(),roiOut.end(),sentinel);captraw_buffer_view overlapOut=viewRect(roiIn.data()+3,W,H,S);req.input=&iv2;req.output=&overlapOut;req.input_roi={0,0,W,H};req.output_roi={0,0,W,H};
  CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_INVALID_ARGUMENT);CHECK(roiIn[3]==static_cast<float>(-1));
  std::fill(roiOut.begin(),roiOut.end(),sentinel);req.input=&iv2;req.output=&ov2;req.input_roi={1,0,2,2};req.output_roi={1,0,2,2};int midCalls=0;captraw_cancel_token midToken={&midCalls,&cancelSecond};req.cancel=&midToken;
  CHECK(op.execute(op.state,&req)==CAPTRAW_ERR_CANCELLED);for(float v:roiOut)CHECK(v==sentinel);req.cancel=nullptr;
  req.input=&iv;req.output=&ov;req.input_roi={0,0,3,1};req.output_roi={0,0,3,1};
 }
 CHECK(op.execute(op.state,nullptr)==CAPTRAW_ERR_INVALID_ARGUMENT);
 captraw_module_unload(&h);CHECK(h==nullptr);
 CHECK(captraw_module_load(argv[1],&id,&h)==CAPTRAW_MODULE_LOAD_OK&&h);
 if(h){const captraw_operator_descriptor&op2=captraw_module_handle_descriptor(h)->operators[0];
  out.assign(12,sentinel);req.params=nullptr;req.params_size=0;req.cancel=nullptr;
  CHECK(op2.execute(op2.state,&req)==CAPTRAW_OK&&out[3]==0.0f);captraw_module_unload(&h);}
 std::printf("captraw_d3d11_chmixer_module_smoke: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
