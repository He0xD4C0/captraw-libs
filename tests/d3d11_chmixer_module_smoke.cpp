// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"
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
 CHECK(op.execute(op.state,nullptr)==CAPTRAW_ERR_INVALID_ARGUMENT);
 captraw_module_unload(&h);CHECK(h==nullptr);
 CHECK(captraw_module_load(argv[1],&id,&h)==CAPTRAW_MODULE_LOAD_OK&&h);
 if(h){const captraw_operator_descriptor&op2=captraw_module_handle_descriptor(h)->operators[0];
  out.assign(12,sentinel);req.params=nullptr;req.params_size=0;req.cancel=nullptr;
  CHECK(op2.execute(op2.state,&req)==CAPTRAW_OK&&out[3]==0.0f);captraw_module_unload(&h);}
 std::printf("captraw_d3d11_chmixer_module_smoke: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
