#include "cx7000/modbus.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/process_wire.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace cx7000;
using namespace std::chrono_literals;
using Bytes=std::vector<std::uint8_t>;
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F>void reject(F fn,const char* message){try{fn();}catch(const std::exception&){return;}throw std::runtime_error(message);}
unsigned little(std::span<const std::uint8_t> bytes,std::size_t offset,unsigned width=4)
{
    require(offset<=bytes.size()&&width<=bytes.size()-offset,"Truncated fake ADS request");unsigned value=0;
    for(unsigned i=0;i<width;++i)value|=unsigned(bytes[offset+i])<<(8*i);
    return value;
}
void patch(Bytes& bytes,std::size_t offset,std::uint64_t value,unsigned width=4)
{
    require(offset<=bytes.size()&&width<=bytes.size()-offset,"Fake image bounds exceeded");for(unsigned i=0;i<width;++i)bytes[offset+i]=std::uint8_t(value>>(8*i));
}
void append(Bytes& bytes,unsigned value,unsigned width=4){const auto at=bytes.size();bytes.resize(at+width);patch(bytes,at,value,width);}
bool all_zero(const Bytes& bytes){return std::all_of(bytes.begin(),bytes.end(),[](auto byte){return byte==0;});}
unsigned checksum(std::span<const std::uint8_t> bytes)
{
    unsigned crc=0xffffffff;for(auto byte:bytes){crc^=byte;for(unsigned i=0;i<8;++i)crc=(crc>>1)^(0xedb88320U&(0U-(crc&1)));}return crc^0xffffffff;
}
std::string words(std::initializer_list<unsigned> values){Bytes bytes;for(auto value:values)append(bytes,value);return {bytes.begin(),bytes.end()};}
std::string object(unsigned type,unsigned id,const std::vector<std::pair<unsigned,std::string>>& fields)
{
    std::string parameters;
    for(const auto& [tag,data]:fields){parameters+=words({0,tag,unsigned(data.size())})+data;parameters.resize((parameters.size()+3)&~std::size_t(3),0);}
    auto bytes=words({type,0,0xf0,0x64000000,id,0,2})+std::string(148,0)+words({unsigned(parameters.size()+12),unsigned(parameters.size()),unsigned(fields.size()),0})+parameters;
    constexpr std::string_view digits="0123456789abcdef";std::string hex;for(unsigned char byte:bytes){hex+=digits[byte>>4];hex+=digits[byte&15];}
    return "<InitCmd><port>10</port><iGrp>3</iGrp><data>"+hex+"</data></InitCmd>";
}
std::vector<Channel> channels()
{
    std::vector<Channel> result;
    for(bool output:{false,true}){
        for(unsigned i=0;i<69;++i){Channel c;c.id=(output?"out.":"in.")+std::to_string(i);c.name=c.id;c.output=output;c.station=1;c.index=(output?0x7000:0x6000)+i*16;c.subindex=1;
            c.type=i<64?Type::boolean:i==64?Type::i16:i==65?Type::f32:i==66?Type::u64:i==67?Type::f64:Type::u8;
            c.bit_length=i<64?1:i==64?16:i==65?32:i==68?3:64;result.push_back(c);}
    }
    return result;
}
std::string configuration(const std::vector<Channel>& points)
{
    using namespace std::string_literals;
    const auto layout=process_image_layout(points);std::array<std::string,2> copies;std::string pdos="<ProcessData>";
    for(bool output:{false,true}){
        pdos+=output?"<Outputs><SyncMan><Pdo>":"<Inputs><SyncMan><Pdo>";
        for(unsigned i=0;i<points.size();++i){const auto& c=points[i];if(c.output!=output)continue;const auto bit=layout.channel_bits[i];const auto plc_bit=(output?process_image_output_address:process_image_input_address)*8+bit;
            copies[output]+=words({unsigned(output),unsigned(output),output?plc_bit:bit,output?bit:plc_bit,c.bit_length,0,0,3});
            pdos+="<Entry><Index>"+std::to_string(c.index)+"</Index><SubIndex>1</SubIndex><BitLen>"+std::to_string(c.bit_length)+"</BitLen><AdsInfo><AmsAddress><AmsPort>11</AmsPort></AmsAddress><IndexGroup>42</IndexGroup><IndexOffset>"+std::to_string((output?0xc1000000U:0xc0000000U)+bit)+"</IndexOffset></AdsInfo></Entry>";
        }
        pdos+=output?"</Pdo></SyncMan></Outputs>":"</Pdo></SyncMan></Inputs>";
    }
    pdos+="</ProcessData>";auto payload=std::string(0x28,0)+words({2,123,456,0})+std::string("\0\0\xe9\x03",4)+pdos;
    return "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><InitCmds>"+object(0x08500001,1,{{0x08500003,"Port_851\0"s},{0x08500006,words({2})},{0x0850000c,"WatchdogPLC\0"s}})
        +object(0x01020060,2,{{0x03002030,words({1})},{0x03002031,words({42})},{0x01020062,copies[0]},{0x01020063,copies[1]},{0x01028066,"\0"s}})
        +object(0x03021010,3,{{0x03022002,payload}})+"</InitCmds></TcBootProject>";
}

class ProcessAdsServer {
public:
    ProcessAdsServer():xml(configuration(channels())),tag(boot_configuration_tag(xml)),memory_(0x100000,0)
    {
        const auto status=process_image_control_address;
        patch(memory_,status,process_wire_magic);patch(memory_,status+4,2);patch(memory_,status+8,128);patch(memory_,status+12,tag);
        patch(memory_,status+20,33);patch(memory_,status+24,33);patch(memory_,status+28,69);patch(memory_,status+32,69);patch(memory_,status+36,2);patch(memory_,status+40,100);patch(memory_,status+44,1);
        patch(memory_,status+60,2);patch(memory_,status+64,3);patch(memory_,status+84,3);patch(memory_,status+88,1);patch(memory_,status+96,1);patch(memory_,status+100,7);patch(memory_,status+104,4096);
        variable(0,"threshold",ProcessImageScalar::i16,0,0xfffb);variable(1,"gain",ProcessImageScalar::f32,1,std::bit_cast<std::uint32_t>(1.25F));variable(2,"total",ProcessImageScalar::u64,0,0x100000002ULL);
        patch(memory_,process_log_address,1);patch(memory_,process_log_address+4,123);patch(memory_,process_log_address+8,unsigned(ProcessImageScalar::u32));patch(memory_,process_log_address+16,42,8);std::memcpy(memory_.data()+process_log_address+24,"ready",6);
        listener_=::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);require(listener_>=0,"Cannot create variable ADS socket");const int reuse=1;::setsockopt(listener_,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse));
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(48898);address.sin_addr.s_addr=htonl(0x7f000004);
        if(::bind(listener_,reinterpret_cast<const sockaddr*>(&address),sizeof(address))||::listen(listener_,4)){::close(listener_);throw std::runtime_error("Cannot bind variable ADS fixture to127.0.0.4:48898");}
        worker_=std::thread([&]{serve();});
    }
    ~ProcessAdsServer(){stop();}
    void finish(){stop();require(error_.empty(),error_.c_str());}
    void set(unsigned offset,unsigned value){std::scoped_lock lock(memory_mutex_);patch(memory_,offset,value);}
    unsigned get(unsigned offset){std::scoped_lock lock(memory_mutex_);return little(memory_,offset);}
    void mode(bool sketch){sketch_=sketch;set(process_image_control_address+16,sketch);}
    void image(bool output,unsigned bit,unsigned count,std::uint64_t value){std::scoped_lock lock(memory_mutex_);require(write_process_bits(std::span(memory_).subspan(output?process_output_snapshot_address:process_input_snapshot_address,process_image_capacity),bit,count,value),"Bad fixture channel extent");}
    Bytes output(){std::scoped_lock lock(memory_mutex_);const auto count=little(memory_,process_image_control_address+24);return {memory_.begin()+process_output_snapshot_address,memory_.begin()+process_output_snapshot_address+count};}
    std::string xml;unsigned tag;
    std::atomic<unsigned> writes{},accepted{},commands{},image_reads{},virtual_ms{},sum_reads{},sum_fields{},outer_cycles{},sum_error{};
    std::atomic<bool> cycle_between_requests{},short_sum{},sum_switch_program{},resize_in_sum{};
    std::atomic<bool> flip_snapshot{},odd_snapshot{},tear_variables{},freeze{};
private:
    void variable(unsigned index,const char* name,ProcessImageScalar scalar,unsigned flags,std::uint64_t value){const auto at=process_variables_address+index*64;patch(memory_,at,2);patch(memory_,at+4,unsigned(scalar));patch(memory_,at+8,flags);patch(memory_,at+16,value,8);std::memcpy(memory_.data()+at+24,name,std::strlen(name)+1);}
    void expire(){if(!sketch_&&deadline_&&virtual_ms>=deadline_){const auto bytes=little(memory_,process_image_control_address+24);std::fill_n(memory_.begin()+process_output_snapshot_address,bytes,0);deadline_=0;}}
    void accept_image(){
        const auto at=process_mailbox_address,status=process_image_control_address;const auto seq=little(memory_,at),timeout=little(memory_,at+4),bytes=little(memory_,at+8);
        if(!seq||bytes!=little(memory_,status+24)||bytes>process_image_capacity||timeout<100||timeout>max_watchdog_ms)return;
        Bytes checked(memory_.begin()+at,memory_.begin()+at+12);checked.insert(checked.end(),memory_.begin()+at+16,memory_.begin()+at+16+bytes);
        if(checksum(checked)!=little(memory_,at+12)||std::int32_t(seq-little(memory_,status+108))<=0)return;
        std::copy_n(memory_.begin()+at+16,bytes,memory_.begin()+process_output_snapshot_address);patch(memory_,status+108,seq);deadline_=virtual_ms+timeout;++accepted;
    }
    void accept_command(std::span<const std::uint8_t> bytes){
        ++commands;require(bytes.size()==32,"Wrong diagnostic command size");const auto status=process_image_control_address,seq=little(bytes,0),op=little(bytes,4),index=little(bytes,8),scalar=little(bytes,12);unsigned result=0;
        if(checksum(bytes.first(28))!=little(bytes,28)||little(bytes,24)!=tag)result=unsigned(ProcessCommandResult::checksum);
        else if(op==unsigned(ProcessCommandKind::write_variable)){
            if(index>=little(memory_,status+84))result=unsigned(ProcessCommandResult::index);
            else {const auto at=process_variables_address+index*64;if(little(memory_,at+8)&1)result=unsigned(ProcessCommandResult::readonly);else if(scalar!=little(memory_,at+4))result=unsigned(ProcessCommandResult::scalar);else std::copy(bytes.begin()+16,bytes.begin()+24,memory_.begin()+at+16);}
        }else if(op==unsigned(ProcessCommandKind::cycle_budget))patch(memory_,status+68,little(bytes,16));
        else if(op==unsigned(ProcessCommandKind::clear_log)){patch(memory_,status+88,0);std::fill_n(memory_.begin()+process_log_address,64*80,0);}
        else if(op==unsigned(ProcessCommandKind::hard_watchdog))result=unsigned(ProcessCommandResult::unsupported);
        else result=unsigned(ProcessCommandResult::unsupported);
        patch(memory_,status+76,seq);patch(memory_,status+80,result);
    }
    Bytes response(const Bytes& request,std::size_t& file_offset,bool top_level=true)
    {
        if(top_level&&cycle_between_requests){
            std::scoped_lock lock(memory_mutex_);const auto cycle=++outer_cycles;
            patch(memory_,process_image_control_address+36,(little(memory_,process_image_control_address+36)+2)&~1U);
            patch(memory_,process_image_control_address+40,cycle);
            patch(memory_,process_input_snapshot_address,cycle);patch(memory_,process_output_snapshot_address,cycle);
            patch(memory_,process_variables_address+16,cycle,8);patch(memory_,process_log_address+4,cycle);patch(memory_,process_log_address+16,cycle,8);
        }
        const auto command=little(request,16,2),port=little(request,6,2);Bytes result;append(result,0);
        if(command==4&&port==851){append(result,5,2);append(result,0,2);}
        else if(command==9&&port==851){
            require(little(request,32)==0xf080,"Unexpected ADS read/write group");
            const auto count=little(request,36);require(count>=4&&count<=64&&little(request,44)==count*12&&request.size()==48+count*12,"Invalid SumRead descriptors");
            std::scoped_lock lock(memory_mutex_);++sum_reads;sum_fields=count;
            if(resize_in_sum.exchange(false))patch(memory_,process_image_control_address+20,34);
            Bytes data(count*4);
            for(unsigned i=0;i<count;++i){
                const auto at=48+i*12;Bytes child(request.begin(),request.begin()+32);patch(child,16,2,2);patch(child,20,12);
                append(child,little(request,at));append(child,little(request,at+4));append(child,little(request,at+8));
                auto answer=response(child,file_offset,false);require(little(answer,0)==0&&little(answer,4)==little(request,at+8),"Invalid modeled SumRead field");
                if(i+1==count&&sum_switch_program.exchange(false))patch(answer,8,tag^1U);
                if(sum_error.load()==i+1)patch(data,i*4,0x703);
                data.insert(data.end(),answer.begin()+8,answer.end());
            }
            require(little(request,40)==data.size(),"SumRead response allocation differs from its descriptors");
            if(short_sum.exchange(false))data.pop_back();
            append(result,data.size());result.insert(result.end(),data.begin(),data.end());
        }
        else if (command == 9 && port == 65535) {
            require(little(request, 32) == 0x2c && little(request, 36) == 0, "Wrong EtherCAT ADS service");
            Bytes reply(request.begin() + 48, request.end());
            require(reply.size() >= 12 && reply[0] == 1, "AL diagnosis must use only EtherCAT reads");
            const auto reg = little(reply, 4, 2);
            if (reg == 0) {
                patch(reply, 2, 4, 2); // Four nodes traversed by auto-increment addressing.
            } else {
                require(reg == 0x0130 && reply.size() == 18, "AL state and code must be read together");
                const unsigned position = (1U - little(reply, 2, 2)) & 0xffff;
                constexpr std::array<unsigned, 4> states{8, 0x14, 0, 2};
                require(position >= 1 && position <= states.size(), "EtherCAT read targeted the wrong position");
                patch(reply, 10, states[position - 1], 2);
                patch(reply, 14, position == 2 ? 0x001e : 0, 2);
                patch(reply, 16, position == 3 ? 0 : 1, 2);
            }
            append(result, reply.size());
            result.insert(result.end(), reply.begin(), reply.end());
        }
        else if(command==9&&port==10000){const auto group=little(request,32);Bytes data;if(group==120){file_offset=0;append(data,1);}else if(group==122){const auto size=std::min<std::size_t>(little(request,40),xml.size()-file_offset);data.insert(data.end(),xml.begin()+file_offset,xml.begin()+file_offset+size);file_offset+=size;}else require(group==121,"Unexpected fake boot file request");append(result,data.size());result.insert(result.end(),data.begin(),data.end());}
        else if (command == 2 && port == 65535) {
            require(little(request, 32) == 0x09 && little(request, 40) == 2, "Wrong master status read");
            const auto station = little(request, 36);
            require(station > 1001 && station <= 1004, "Master lookup used the wrong fixed station address");
            append(result, 2);
            append(result, station == 1002 ? 0x42 : 2, 1);
            append(result, station == 1003 ? 2 : 0, 1);
        }
        else if(command==2&&port==851){
            require(little(request,32)==0x4040,"Wrong variable status ADS group");const auto offset=little(request,36),bytes=little(request,40);Bytes data;
            std::scoped_lock lock(memory_mutex_);expire();
            if(offset==0x5e8ac){append(data,tag);append(data,sketch_?process_sketch_signature:process_receiver_signature);}
            else{
                require(offset<=memory_.size()&&bytes<=memory_.size()-offset,"Variable ADS read exceeds area0");
                if(offset==process_image_control_address){if(sketch_&&!freeze&&!cycle_between_requests)patch(memory_,offset+40,little(memory_,offset+40)+1);if(odd_snapshot)patch(memory_,offset+36,little(memory_,offset+36)|1U);}
                if(offset==process_image_control_address+36&&flip_snapshot)patch(memory_,offset,little(memory_,offset)+2);
                data.assign(memory_.begin()+offset,memory_.begin()+offset+bytes);
                if(offset>=process_input_snapshot_address&&offset<process_output_snapshot_address+process_image_capacity)++image_reads;
                if(offset==process_variables_address&&tear_variables.exchange(false)){
                    const auto at=2*64+16;patch(data,at,0xaaaaaaaa00000002ULL,8);patch(memory_,process_variables_address+at,0x1111111122222222ULL,8);patch(memory_,process_image_control_address+36,little(memory_,process_image_control_address+36)+2);
                }
            }
            require(data.size()==bytes,"Incorrect fake process status read size");append(result,data.size());result.insert(result.end(),data.begin(),data.end());
        }else if(command==3&&port==851){
            require(little(request,32)==0x4040,"Wrong variable write ADS group");const auto offset=little(request,36),bytes=little(request,40);require(request.size()==44+bytes,"Wrong variable ADS write length");std::scoped_lock lock(memory_mutex_);
            if(offset>=process_mailbox_address&&offset<process_mailbox_address+16+process_image_capacity){require(offset+bytes<=process_mailbox_address+16+process_image_capacity,"Mailbox write exceeds bounds");std::copy(request.begin()+44,request.end(),memory_.begin()+offset);++writes;accept_image();}
            else if(offset==process_command_address){accept_command(std::span(request).subspan(44));}
            else if(offset==0x5e8a4){require(bytes==4,"Wrong sketch run-control size");const auto control=little(request,44);require(control==0||control==0x53544f50,"Wrong sketch run-control value");patch(memory_,process_image_control_address+44,control?0:1);if(control)std::fill_n(memory_.begin()+process_output_snapshot_address,little(memory_,process_image_control_address+24),0);}
            else throw std::runtime_error("Unexpected variable controller write address");
        }else throw std::runtime_error("Unexpected variable ADS request");
        return result;
    }
    static bool receive(int socket,std::uint8_t* data,std::size_t bytes){std::size_t got=0;while(got<bytes){const auto count=::recv(socket,data+got,bytes-got,0);if(count<0&&errno==EINTR)continue;if(count<=0&&!got)return false;require(count>0,"Truncated variable ADS request");got+=count;}return true;}
    static void send(int socket,const Bytes& bytes){std::size_t at=0;while(at<bytes.size()){const auto count=::send(socket,bytes.data()+at,bytes.size()-at,MSG_NOSIGNAL);if(count<0&&errno==EINTR)continue;require(count>0,"Cannot send variable ADS response");at+=count;}}
    void serve()noexcept{
        try{while(!stopping_){const int socket=::accept4(listener_,nullptr,nullptr,SOCK_CLOEXEC);if(socket<0&&stopping_)break;require(socket>=0,"Cannot accept variable ADS connection");{std::scoped_lock lock(socket_mutex_);client_=socket;}
            try{std::size_t file_offset=0;for(;;){Bytes tcp(6);if(!receive(socket,tcp.data(),6))break;const auto size=little(tcp,2);require(size>=32&&size<=65536,"Invalid variable ADS frame length");Bytes request(size);require(receive(socket,request.data(),size),"Missing variable ADS packet");const auto data=response(request,file_offset);Bytes answer(request.begin(),request.begin()+32);std::swap_ranges(answer.begin(),answer.begin()+8,answer.begin()+8);answer[18]=5;answer[19]=0;patch(answer,20,data.size());patch(answer,24,0);answer.insert(answer.end(),data.begin(),data.end());Bytes frame{0,0};append(frame,answer.size());frame.insert(frame.end(),answer.begin(),answer.end());send(socket,frame);}}
            catch(...){std::scoped_lock lock(socket_mutex_);::close(client_);client_=-1;throw;}{std::scoped_lock lock(socket_mutex_);::close(client_);client_=-1;}}
        }catch(const std::exception& error){if(!stopping_)error_=error.what();}
    }
    void stop(){if(!worker_.joinable())return;stopping_=true;::shutdown(listener_,SHUT_RDWR);{std::scoped_lock lock(socket_mutex_);if(client_>=0)::shutdown(client_,SHUT_RDWR);}worker_.join();::close(listener_);}
    Bytes memory_;unsigned deadline_{};std::atomic<bool> sketch_{},stopping_{};std::recursive_mutex memory_mutex_;std::mutex socket_mutex_;int listener_{-1},client_{-1};std::thread worker_;std::string error_;
};

Bus fixture_bus()
{
    return {{"127.0.0.4","2.3.4.5.6.7","Synthetic variable image controller"},"2.3.4.5.2.1",1,
            {{1,1001,{2,123,456},0,8,"Synthetic mixed terminal"}},"192.0.2.40.1.1"};
}

void bus_al_diagnostics()
{
    ProcessAdsServer server;
    auto bus = fixture_bus();
    bus.configured.resize(5);
    bus.physical_count = 5;
    const auto report = read_bus_al_status(bus);
    require(report.physical_count == 4 && report.terminals.size() == 5, "AL diagnosis lost a missing terminal position");
    const auto& terminals = report.terminals;
    require(terminals[0].operational(), "Healthy EtherCAT terminal was not recognized");
    require(terminals[1].status == 0x14 && terminals[1].code == 0x001e && !terminals[1].operational(),
            "AL error flag or exact code was lost");
    require(!terminals[2].status && !terminals[2].read_error.empty() && terminals[3].status == 2,
            "A missing response obscured a subsequent terminal");
    require(!terminals[4].status && !terminals[4].read_error.empty(), "Missing terminal masqueraded as a valid state");
    require(!TerminalAlStatus{0x18, 0x001e, {}}.operational(), "OP with the error flag was accepted");
    bus.configured.resize(4);
    bus.physical_count = 4;
    for (unsigned i = 0; i < bus.configured.size(); ++i) bus.configured[i].station = 1001 + i;
    const auto master = read_bus_al_status(bus);
    require(master.terminals[1].master_status == 0x42 && master.terminals[2].link_status == 2,
            "Master initialization and link status were lost");
    server.finish();
}
void cycle_serviced_snapshots(ProcessAdsServer& server)
{
    server.mode(true);server.cycle_between_requests=true;
    const auto bus=fixture_bus();OutputReceiver receiver(bus.controller,bus.local_net_id,server.tag,true);
    for(unsigned i=0;i<3;++i){
        const auto sums=server.sum_reads.load();const auto status=receiver.status();
        require(status.acknowledged==little(status.input_image,0)&&status.acknowledged==little(status.output_image,0),
                "Cycle-serviced status mixed process-image generations");
        require(server.sum_reads==sums+1&&server.sum_fields==6,"Process snapshot was split across ADS requests");
    }
    const auto diagnostics=receiver.diagnostics();
    require(diagnostics.cycles==diagnostics.state.acknowledged&&diagnostics.cycles==diagnostics.state.inputs
            &&diagnostics.cycles==diagnostics.state.outputs&&diagnostics.cycles==diagnostics.variables[0].value
            &&diagnostics.cycles==diagnostics.log[0].value,"Cycle-serviced diagnostics mixed publication generations");
    receiver.command(ProcessCommandKind::cycle_budget,0,0,25);
    require(server.commands==1&&server.get(process_image_control_address+68)==25&&server.writes==0,
            "Cycle-serviced command acknowledgement failed or wrote outputs");
    server.flip_snapshot=true;reject([&]{receiver.status();},"Mutation within one SumRead bypassed seqlock");server.flip_snapshot=false;
    server.odd_snapshot=true;reject([&]{receiver.status();},"Odd publication inside SumRead was accepted");server.odd_snapshot=false;server.set(process_image_control_address+36,2);
    server.sum_error=3;reject([&]{receiver.status();},"SumRead field error was ignored");server.sum_error=0;
    server.short_sum=true;reject([&]{receiver.status();},"Short SumRead reply was accepted");
    server.sum_switch_program=true;reject([&]{receiver.status();},"Program identity changed within SumRead was accepted");
    const auto before=server.sum_reads.load();server.resize_in_sum=true;const auto resized=receiver.status();
    require(resized.input_image.size()==34&&server.sum_reads==before+2,"Changed image extent was not reread coherently");
    server.set(process_image_control_address+20,process_image_capacity);
    server.set(process_image_control_address+24,process_image_capacity);
    server.image(false,(process_image_capacity-1)*8,8,0x5a);
    server.image(true,(process_image_capacity-1)*8,8,0xa5);
    const auto full=receiver.status();
    require(full.input_image.size()==process_image_capacity&&full.output_image.size()==process_image_capacity
            &&full.input_image.back()==0x5a&&full.output_image.back()==0xa5&&server.sum_fields==36,
            "Maximum process images were truncated or split across ADS requests");
    const auto full_diagnostics=receiver.diagnostics();
    require(full_diagnostics.state.input_image.back()==0x5a&&full_diagnostics.state.output_image.back()==0xa5
            &&full_diagnostics.cycles==full_diagnostics.variables[0].value&&server.sum_fields==39,
            "Maximum diagnostic snapshot was truncated or mixed across cycles");
    require(server.writes==0,"Snapshot error handling emitted an output frame");
}

void expected_program_modes(ProcessAdsServer& server)
{
    for (const auto actual : {ProgramKind::io, ProgramKind::sketch}) {
        server.mode(actual == ProgramKind::sketch);
        Gateway gateway(false);
        gateway.preview(fixture_bus(), channels());
        server.image(true,63,1,1);
        const auto wrong = actual == ProgramKind::io ? ProgramKind::sketch : ProgramKind::io;
        const auto before = server.output();
        const auto writes = server.writes.load();
        const auto reject_mode = [&] {
            try { gateway.activate(wrong); }
            catch (const std::runtime_error& error) {
                require(std::string(error.what()).find("kompilieren und hochladen") != std::string::npos,
                        "Mode mismatch omitted the compile/upload instruction");
                return;
            }
            throw std::runtime_error("Wrong expected program kind was accepted");
        };
        reject_mode();
        require(!gateway.view().active && server.writes == writes && server.output() == before,
                "Fresh mode mismatch activated gateway or sent an output image");
        gateway.activate(actual);
        require(gateway.view().active && gateway.view().standalone == (actual == ProgramKind::sketch),
                "Matching expected program kind failed to activate");
        require(actual == ProgramKind::io ? server.writes > writes && all_zero(server.output())
                                         : server.writes == writes && server.output() == before,
                "Matching mode did not preserve its normal output ownership");
        server.image(true,63,1,1);
        const auto active_writes = server.writes.load();
        const auto active_reads = server.image_reads.load();
        const auto active_image = server.output();
        reject_mode();
        require(gateway.view().active && gateway.view().standalone == (actual == ProgramKind::sketch)
                && server.writes == active_writes && server.image_reads == active_reads && server.output() == active_image,
                "Active mode mismatch changed state, contacted process data or sent an output image");
        gateway.activate(actual);
        gateway.activate();
        require(server.writes == active_writes && server.image_reads == active_reads && server.output() == active_image,
                "Matching active mode or legacy activation unexpectedly touched the receiver");
        gateway.deactivate();
    }
}

void fill_inputs(ProcessAdsServer& server)
{
    server.image(false,63,1,1);server.image(false,64,16,0xfff9);server.image(false,96,32,std::bit_cast<std::uint32_t>(3.5F));
    server.image(false,128,64,0xfedcba9876543210ULL);server.image(false,192,64,std::bit_cast<std::uint64_t>(-1.25));server.image(false,256,3,5);
}
void gateway_images(ProcessAdsServer& server)
{
    const auto bus=fixture_bus();Gateway gateway(false);gateway.preview(bus,channels());fill_inputs(server);gateway.timeout(100ms);gateway.activate();
    const auto view=gateway.view();require(view.active&&view.program_extended&&!view.standalone,"Gateway did not identify extended receiver");
    require(gateway.read(Area::discrete,63,1)==std::vector<std::uint16_t>{1},"Input beyond bit31 was lost");
    require(gateway.read(Area::input,0,1)==std::vector<std::uint16_t>{0xfff9},"Signed16 input bits were changed");
    require(gateway.read(Area::input,1,2)==std::vector<std::uint16_t>({0x4060,0}),"Float32 Modbus word order differs");
    require(gateway.read(Area::input,3,4)==std::vector<std::uint16_t>({0xfedc,0xba98,0x7654,0x3210}),"UInt64 Modbus word order differs");
    require(gateway.read(Area::input,7,4)==std::vector<std::uint16_t>({0xbff4,0,0,0}),"Float64 Modbus word order differs");
    require(gateway.read(Area::input,11,1)==std::vector<std::uint16_t>{5},"BIT3 input value differs");
    const std::array<std::uint8_t,5> coil{5,0,63,0xff,0};require(modbus_response(gateway,1,coil)==Bytes(coil.begin(),coil.end()),"Coil63 write rejected");
    const std::array<std::uint16_t,1> signed_value{0xffef};gateway.write(Area::holding,0,signed_value);
    const std::array<std::uint16_t,2> float_value{0x4020,0};gateway.write(Area::holding,1,float_value);
    const std::array<std::uint16_t,4> integer_value{0x0123,0x4567,0x89ab,0xcdef};gateway.write(Area::holding,3,integer_value);
    const std::array<std::uint16_t,4> double_value{0x4009,0x21fb,0x5444,0x2d18};gateway.write(Area::holding,7,double_value);
    const std::array<std::uint16_t,1> small{7},overflow{8};gateway.write(Area::holding,11,small);
    reject([&]{gateway.write(Area::holding,11,overflow);},"BIT3 Modbus write silently truncated an overflowing value");
    gateway.set_override_enabled("out.68",true);reject([&]{gateway.set_override_value("out.68","8");},"BIT3 override silently truncated an overflowing value");gateway.set_override_enabled("out.68",false);
    const auto now=Gateway::Clock::now();gateway.cycle(now);gateway.cycle(now+50ms);
    const auto image=server.output();std::uint64_t value{};
    require(image.size()==33&&read_process_bits(image,63,1,value)&&value==1,"Variable output bit63 was not transmitted");
    require(read_process_bits(image,64,16,value)&&value==0xffef,"Signed16 output wire bits differ");
    require(read_process_bits(image,96,32,value)&&value==0x40200000,"Float32 output wire bits differ");
    require(read_process_bits(image,128,64,value)&&value==0x0123456789abcdefULL,"UInt64 output wire bits differ");
    require(read_process_bits(image,192,64,value)&&value==0x400921fb54442d18ULL,"Float64 output wire bits differ");
    require(read_process_bits(image,256,3,value)&&value==7&&(image.back()&0xf8)==0,"Full image padding was not cleared");
    gateway.cycle(now+150ms);require(all_zero(server.output()),"Expired Modbus values retained output bytes");
    gateway.deactivate();
}
void direct_transport(ProcessAdsServer& server)
{
    const auto bus=fixture_bus();OutputReceiver receiver(bus.controller,bus.local_net_id,server.tag,true);const auto initial=receiver.status();
    require(initial.extended&&initial.input_image.size()==33&&initial.output_image.size()==33,"Variable image extent differs");
    auto writes=server.writes.load();reject([&]{receiver.send(100ms,0U);},"Legacy output sender accepted variable image");reject([&]{receiver.send(100ms,Bytes(32));},"Short image accepted");reject([&]{receiver.send(99ms,Bytes(33));},"Invalid watchdog timeout accepted");require(server.writes==writes,"Invalid send wrote a controller image");
    server.set(process_image_control_address+108,UINT32_MAX);Bytes output(33,0);output[7]=0x80;output[32]=7;
    receiver.send(100ms,output);require(server.get(process_image_control_address+108)==1&&server.output()==output,"Frame sequence rollover/CRC/full image failed");
    server.virtual_ms=100;require(all_zero(receiver.status().output_image),"Controller watchdog did not clear complete image");
    server.set(process_image_control_address+20,process_image_capacity);server.set(process_image_control_address+24,process_image_capacity);
    const auto read_before=server.image_reads.load();auto maximum=receiver.status();require(maximum.input_image.size()==65536&&maximum.output_image.size()==65536&&server.image_reads>=read_before+32,"Maximum image was not read in bounded ADS chunks");
    Bytes large(65536);for(unsigned i=0;i<large.size();++i)large[i]=std::uint8_t(i%251);writes=server.writes.load();receiver.send(500ms,large);require(server.output()==large&&server.writes==writes+17,"Maximum output image was not uploaded as bounded chunks");
    const auto reads=server.image_reads.load();server.set(process_image_control_address+20,65537);reject([&]{receiver.status();},"Oversized controller image descriptor accepted");require(server.image_reads==reads,"Oversized descriptor triggered image reads");server.set(process_image_control_address+20,33);server.set(process_image_control_address+24,33);
    server.flip_snapshot=true;reject([&]{receiver.status();},"Torn process snapshot accepted");server.flip_snapshot=false;
    server.odd_snapshot=true;reject([&]{receiver.status();},"Odd process seqlock accepted");server.odd_snapshot=false;server.set(process_image_control_address+36,2);
    server.set(process_image_control_address+8,124);reject([&]{receiver.status();},"Wrong status ABI size accepted");server.set(process_image_control_address+8,128);
}
void signed_partial_images(ProcessAdsServer& server)
{
    auto points = channels();
    for (auto& point : points) if (point.id == "in.64" || point.id == "out.64") point.bit_length = 12;
    server.xml = configuration(points);
    server.tag = boot_configuration_tag(server.xml);
    server.set(process_image_control_address + 12, server.tag);
    server.image(false, 64, 12, 0xff9);
    Gateway gateway(false);
    gateway.preview(fixture_bus(), points);
    require(export_json(gateway.view(), "127.0.0.1", 1505).find("-2048 to 2047") != std::string::npos, "Signed12 exported range advertises the larger storage type");
    gateway.activate();
    require(gateway.read(Area::input, 0, 1) == std::vector<std::uint16_t>{0xfff9}, "Signed12 input was not sign extended into its Modbus register");
    const std::array<std::uint16_t, 1> valid{0xffef}, overflow{2048};
    gateway.write(Area::holding, 0, valid);
    reject([&]{gateway.write(Area::holding, 0, overflow);}, "Signed12 positive Modbus overflow was truncated");
    gateway.set_override_enabled("out.64", true);
    reject([&]{gateway.set_override_value("out.64", "-2049");}, "Signed12 negative override overflow was truncated");
    gateway.set_override_value("out.64", "-2048");
    gateway.cycle();
    std::uint64_t raw{};
    require(read_process_bits(server.output(), 64, 12, raw) && raw == 0x800, "Signed12 output was not encoded as a twelve-bit two's complement value");
    gateway.deactivate();
}

void standalone_diagnostics(ProcessAdsServer& server)
{
    server.mode(true);const auto bus=fixture_bus();Gateway gateway(false);gateway.preview(bus,channels());const auto writes=server.writes.load();gateway.activate();
    require(gateway.view().standalone&&gateway.view().program_running,"Variable standalone mode not detected");
    gateway.cycle();require(server.writes==writes,"Standalone monitor wrote an I/O image");
    const std::array<std::uint8_t,5> coil{5,0,63,0,0};require(modbus_response(gateway,1,coil)==Bytes({0x85,1}),"Modbus overwrote autonomous output");
    reject([&]{gateway.set_override_enabled("out.63",true);},"Standalone override accepted");
    auto diagnostics=gateway.program_diagnostics();require(diagnostics.variables.size()==3&&diagnostics.variables[0].name=="threshold"&&diagnostics.variables[1].readonly&&diagnostics.log.size()==1&&diagnostics.log[0].message=="ready","Variable/log directory decoded incorrectly");
    require(diagnostics.state.last_cycle_us==2000&&diagnostics.state.max_cycle_us==3000,"Cycle duration units differ");
    const auto commands=server.commands.load();gateway.set_program_variable(0,unsigned(ProcessImageScalar::i16),"-19");require(server.get(process_variables_address+16)==0xffed&&server.commands==commands+1,"Typed program variable write differs");
    reject([&]{gateway.set_program_variable(1,unsigned(ProcessImageScalar::f32),"2.5");},"Readonly program variable accepted");reject([&]{gateway.set_program_variable(0,unsigned(ProcessImageScalar::f32),"2.5");},"Wrong scalar program write accepted");require(server.commands==commands+1,"Invalid program variable request reached controller");
    gateway.set_program_variable(2,unsigned(ProcessImageScalar::u64),"18446744073709551615");
    require(server.get(process_variables_address+2*64+16)==UINT32_MAX&&server.get(process_variables_address+2*64+20)==UINT32_MAX,"UInt64 diagnostic write lost high bits");
    gateway.set_program_budget(25ms);require(gateway.program_diagnostics().budget_ms==25,"Cycle budget command not acknowledged");
    reject([&]{gateway.set_program_budget(100ms,true);},"Native watchdog command failure was not reported");
    server.tear_variables=true;diagnostics=gateway.program_diagnostics();require(diagnostics.variables[2].value==0x1111111122222222ULL,"Diagnostic variables accepted a torn64-bit publication");
    server.set(process_image_control_address+84,129);reject([&]{gateway.program_diagnostics();},"Oversized variable directory accepted");server.set(process_image_control_address+84,3);
    gateway.clear_program_log();require(gateway.program_diagnostics().log.empty(),"Log clear command did not clear published history");
    gateway.set_program_running(false);require(!gateway.view().program_running&&all_zero(server.output()),"Standalone STOP did not clear complete output image");
    gateway.set_program_running(true);
    server.image(true,63,1,1);
    const auto now=Gateway::Clock::now();gateway.cycle(now);server.freeze=true;gateway.cycle(now+1001ms);
    require(!gateway.view().active&&gateway.view().standalone&&gateway.view().hardware_error.find("heartbeat stopped")!=std::string::npos
            &&server.output()[7]==0x80&&server.writes==writes,"Extended heartbeat fault touched autonomous outputs or was not detected");
    server.freeze=false;gateway.activate();gateway.deactivate();
    require(server.writes==writes&&gateway.view().program_running,"Stopping the monitor wrote image or stopped the sketch");
}
}
int main()
{
    try{require(checksum(Bytes{'1','2','3','4','5','6','7','8','9'})==0xcbf43926,"Invalid test CRC32");bus_al_diagnostics();{ProcessAdsServer server;cycle_serviced_snapshots(server);server.finish();}{ProcessAdsServer server;expected_program_modes(server);server.finish();}{ProcessAdsServer server;gateway_images(server);direct_transport(server);standalone_diagnostics(server);server.finish();}{ProcessAdsServer server;signed_partial_images(server);server.finish();}}
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
