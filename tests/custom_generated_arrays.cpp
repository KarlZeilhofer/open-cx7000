// ARM runner for the wide-mixed-program fixture: its generated pin arrays are
// externally visible inline constexpr objects, so GCC accesses them via a GOT.
#include <cx7000/sketch_runtime.hpp>
#include "cx7000_io.hpp"
#include <sys/mman.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>
#ifndef CX7000_TEST_I16_PIN
#define CX7000_TEST_I16_PIN cx7000::io::io_RTD_Inputs_Channel_1_Value
#endif
namespace {
using namespace cx7000;
void clock_read(std::uint32_t* stamp){stamp[0]=123;stamp[1]=0;}
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void* verify(const std::vector<std::uint8_t>& image,unsigned seed){
 auto* area=static_cast<std::uint8_t*>(mmap(nullptr,0x100000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
 auto* code=static_cast<std::uint8_t*>(mmap(nullptr,0x100000,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
 check(area!=MAP_FAILED&&code!=MAP_FAILED,"model maps failed");std::memcpy(code,image.data(),image.size());
 auto* resident=reinterpret_cast<SketchResidentMemory*>(area+0x5e6a4);auto* header=reinterpret_cast<SketchModuleHeader*>(code);
 auto* status=reinterpret_cast<ProcessRuntimeStatus*>(area+process_image_control_address);resident->clock_import=reinterpret_cast<std::uintptr_t>(clock_read);
 auto entry=reinterpret_cast<void(*)(SketchResidentMemory*,SketchModuleHeader*)>(reinterpret_cast<std::uintptr_t>(code+header->entry_offset)|1);
 __builtin___clear_cache(reinterpret_cast<char*>(code),reinterpret_cast<char*>(code+image.size()));
 auto input=std::span<std::uint8_t>(area+process_image_input_address,io::input_bytes);
 auto output=std::span<std::uint8_t>(area+process_image_output_address,io::output_bytes);
 const auto run=[&](unsigned pattern){
  for(unsigned i=0;i<io::digital_inputs.size();++i)check(write_process_bits(input,io::digital_inputs[i].bit_offset,1,((i+pattern)%3)==0),"input pin outside image");
  check(write_process_bits(input,CX7000_TEST_I16_PIN.bit_offset,16,0xfedc),"numeric pin outside image");
  entry(resident,header);check(resident->signature==process_sketch_signature&&resident->run_state==1&&status->fault==ProcessFault::none,"generated array module fault");
  for(unsigned i=0;i<io::digital_outputs.size();++i){std::uint64_t got{},wanted{};check(read_process_bits(output,io::digital_outputs[i].bit_offset,1,got)&&read_process_bits(input,io::digital_inputs[i%io::digital_inputs.size()].bit_offset,1,wanted)&&got==wanted,"generated typed arrays were not relocated or mapped correctly");}
 };
 run(seed);run(seed+1);run(seed+2);
 auto* log=reinterpret_cast<ProcessLogEntry*>(area+process_log_address);
 check(status->log_sequence==1&&log[0].scalar==unsigned(ProcessImageScalar::i16)&&log[0].value==0xfedc&&!std::strcmp(log[0].message,"numeric input"),"typed signed input log failed");
 std::memset(code+header->data_offset,0x5a,header->data_bytes);std::memset(code+header->bss_offset,0x66,header->bss_bytes);resident->initialized=0;run(seed+3);
 check(status->cycles==1&&status->log_sequence==1,"repeat initialization did not restore generated GOT pointers");
 munmap(area,0x100000);return code;
}
}
int main(int argc,char**argv){try{check(argc==2,"usage: custom_generated_arrays module.bin");std::ifstream f(argv[1],std::ios::binary);std::vector<std::uint8_t> image{std::istreambuf_iterator<char>(f),{}};auto* a=verify(image,1);auto* b=verify(image,2);check(a!=b,"module bases equal");munmap(a,0x100000);munmap(b,0x100000);std::cout<<"Generated digital pin arrays, signed analog log and GOT restart passed at distinct ARM bases.\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
