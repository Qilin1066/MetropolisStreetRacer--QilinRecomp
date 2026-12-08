#include "gdrom.hpp"
#include <filesystem>
#include <fstream>
#include <cstdio>
int main(int argc,char** argv) {
    namespace fs=std::filesystem;
    if(argc!=2)return 2;
    const auto root=fs::absolute(argv[1]).lexically_normal();
    if(root.parent_path()!=fs::current_path() || !root.filename().string().starts_with("disc-text-"))return 2;
    fs::create_directories(root);
    struct Cleanup{fs::path root;~Cleanup(){std::error_code ec;fs::remove_all(root,ec);}}cleanup{root};
    for(const char* name:{"one.bin","two.bin","three.bin"}){std::ofstream file(root/name,std::ios::binary);file.seekp(2351);file.put(0);}
    const std::string gdi="3\n1 0 4 2352 one.bin 0\n2 1 0 2352 two.bin 0\n3 45000 4 2352 three.bin 0\n";
    const std::string cue="REM SINGLE-DENSITY AREA\nFILE \"one.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"
        "FILE \"two.bin\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\nREM HIGH-DENSITY AREA\n"
        "FILE \"three.bin\" BINARY\nTRACK 03 MODE1/2352\nINDEX 01 00:00:00\n";
    unsigned failed=0;
    const auto check=[&](const char* name,const std::string& text,bool valid){
        const auto path=root/name;
        {std::ofstream file(path,std::ios::binary|std::ios::trunc);file.write(text.data(),std::streamsize(text.size()));}
        const auto disc=qilin::GdRom::open(path);
        if(bool(disc)!=valid){++failed;std::fprintf(stderr,"FAIL %s: %s\n",name,disc?"accepted":disc.error().c_str());}
    };
    check("plain.gdi",gdi,true);check("plain.cue",cue,true);
    check("bom.gdi","\xEF\xBB\xBF"+gdi,true);check("bom.cue","\xEF\xBB\xBF"+cue,true);
    check("inner.gdi","\n\xEF\xBB\xBF"+gdi,false);check("inner.cue","\n\xEF\xBB\xBF"+cue,false);
    check("far.gdi","4"+gdi.substr(1) + "4 4294967295 4 2352 one.bin 0\n",false);
    check("bad-keyword.cue","REMARK invalid\n"+cue,false);
    check("bad-track.cue",std::string(cue).replace(cue.find("TRACK"),5,"TRACKED"),false);
    check("extra-track-field.cue",std::string(cue).replace(cue.find("MODE1/2352"),10,"MODE1/2352 extra"),false);
    check("bad-quote.gdi",std::string(gdi).replace(gdi.find("one.bin"),7,"\"one.bin"),false);
    check("large.gdi",gdi+std::string(1024*1024, '\n'),false);
    {
        std::ofstream shared(root/"shared.bin",std::ios::binary);
        shared.put(11);
        shared.seekp(2352);
        shared.put(22);
        shared.seekp(4703);
        shared.put(0);
    }
    check("shared.gdi","3\n1 0 4 2352 shared.bin 0\n2 1 0 2352 shared.bin 2352\n3 45000 4 2352 three.bin 0\n",true);
    if (const auto shared = qilin::GdRom::open(root/"shared.gdi")) {
        if (shared->tracks[0].sectors != 1 || shared->tracks[1].sectors != 1) ++failed;
        const auto track = shared->read_audio(1, 1);
        if (!track || track->front() != 22) ++failed;
    }
    return failed?1:0;
}
