#define CPPHTTPLIB_USE_POLL
#define CPPHTTPLIB_THREAD_POOL_COUNT 32
#include <fmt/format.h>
#include <fmt/printf.h>
#include <fmt/os.h>
#include <fmt/chrono.h>
#include <fmt/ranges.h>
#include <iostream>
#include <map>
#include "httplib.h"
#include "sqlwriter.hh"
#include "argparse/argparse.hpp"
#include <sys/resource.h>
#include "jsonhelper.hh"
#include "support.hh"
#include "pugixml.hpp"
#include "inja.hpp"
#include "thingpool.hh"
#include "sws.hh"
#include "search.hh"
#include "ical.hh"
#include "sitemaps.hh"
#include "meta.hh"
#include <sqlite3.h>

using namespace std;
void addTkUserManagement(SimpleWebSystem& sws, const std::string& mailserver,
			 const std::string& fromaddr,
			 const std::string& baseUrl);


template<class UnaryFunction>
void recursive_iterate(nlohmann::json& j, UnaryFunction f)
{
    for(auto it = j.begin(); it != j.end(); ++it)
    {
        if (it->is_structured())
        {
            recursive_iterate(*it, f);
        }
        else
        {
            f(it);
        }
    }
}

void bulkEscape(nlohmann::json& j)
{
  recursive_iterate(j, [](auto& item) {
    if(item->is_string()) {
      (*item) = htmlEscape(*item);
    }
  });
}

static string getReasonableJPEG(const std::string& id)
{
  if(isPresentNonEmpty(id, "photoscache", ".jpg") && cacheIsNewer(id, "photoscache", ".jpg", "photos")) {
    string fname = makePathForId(id, "photoscache", ".jpg");
    FILE* pfp = fopen(fname.c_str(), "r");
    if(!pfp)
      throw runtime_error("Unable to get cached photo "+id+": "+string(strerror(errno)));
    
    shared_ptr<FILE> fp(pfp, fclose);
    char buffer[4096];
    string ret;
    for(;;) {
      int len = fread(buffer, 1, sizeof(buffer), fp.get());
      if(!len)
	break;
      ret.append(buffer, len);
    }
    if(!ferror(fp.get())) {
      fmt::print("Had a cache hit for {} photo\n", id);
      return ret;
    }
    // otherwise fall back to normal process
  }
  // 
  string fname = makePathForId(id, "photos");
  string command = fmt::format("convert -resize 400 -format jpeg - - < '{}'",
			  fname);
  FILE* pfp = popen(command.c_str(), "r");
  if(!pfp)
    throw runtime_error("Unable to perform conversion for '"+command+"': "+string(strerror(errno)));
  
  shared_ptr<FILE> fp(pfp, pclose);
  char buffer[4096];
  string ret;
  for(;;) {
    int len = fread(buffer, 1, sizeof(buffer), fp.get());
    if(!len)
      break;
    ret.append(buffer, len);
  }
  if(ferror(fp.get()))
    throw runtime_error("Unable to perform pandoc: "+string(strerror(errno)));

  string rsuffix ="."+to_string(getRandom64());
  string oname = makePathForId(id, "photoscache", "", true);
  {
    auto out = fmt::output_file(oname+rsuffix);
    out.print("{}", ret);
  }
  if(rename((oname+rsuffix).c_str(), (oname+".jpg").c_str()) < 0) {
    unlink((oname+rsuffix).c_str());
    fmt::print("Rename of cached JPEG failed\n");
  }
  
  return ret;
}


// for verslag XML, this makes html w/o <html> etc, for use in a .div
static string getHtmlForDocument(const std::string& id, bool bare=false)
{
  string suffix = bare ? ".div" : ".html";
  if(isPresentNonEmpty(id, "doccache", suffix) && cacheIsNewer(id, "doccache", suffix, "docs")) {
    string fname = makePathForId(id, "doccache", suffix);
    string ret = getContentsOfFile(fname);
    fmt::print("Cache hit in {} for {}, bare={}\n", __FUNCTION__, id, bare);
    if(!ret.empty())
      return ret;
    // otherwise fall back to normal process
  }
  
  string fname = makePathForId(id);
  string command;

  if(isDocx(fname))
    command = fmt::format("pandoc {} -f docx   --embed-resources  --variable maxwidth=72em -t html '{}'",
			  bare ? "" : "-s", fname);
  else if(isRtf(fname))
    command = fmt::format("pandoc {} -f rtf   --embed-resources  --variable maxwidth=72em -t html '{}'",
			  bare ? "" : "-s",
			  fname);
  else if(isDoc(fname))
    command = fmt::format("echo '<pre>' ; catdoc < '{}'; echo '</pre>'",
			  fname);
  else if(isXML(fname))
    command = fmt::format("xmlstarlet tr tk-div.xslt < '{}'",
			  fname);
  else
    command = fmt::format("pdftohtml {} {} -dataurls -stdout", bare ? "": "-s", fname);

  fmt::print("Command: {} {} \n", command, isXML(fname));
  FILE* pfp = popen(command.c_str(), "r");
  if(!pfp)
    throw runtime_error("Unable to perform conversion for '"+command+"': "+string(strerror(errno)));
  
  shared_ptr<FILE> fp(pfp, pclose);
  char buffer[4096];
  string ret;
  for(;;) {
    int len = fread(buffer, 1, sizeof(buffer), fp.get());
    if(!len)
      break;
    ret.append(buffer, len);
  }
  if(ferror(fp.get()))
    throw runtime_error("Unable to perform pdftotext: "+string(strerror(errno)));

  if(bare) { // xmlstarlet somehow always emits this
    string remove="<!DOCTYPE html>\n";
    if(ret.substr(0, remove.size())==remove)
      ret = ret.substr(remove.size());      
  }
  
  string rsuffix ="."+to_string(getRandom64());
  string oname = makePathForId(id, "doccache", "", true);
  {
    auto out = fmt::output_file(oname+rsuffix);
    out.print("{}", ret);
  }
  if(rename((oname+rsuffix).c_str(), (oname+suffix).c_str()) < 0) {
    unlink((oname+rsuffix).c_str());
    fmt::print("Rename of cached HTML failed\n");
  }
  return ret;
}

static string getRawDocument(const std::string& id, unsigned int version=0)
{
  string fname;
  if(!version && isPresentNonEmpty(id, "improvdocs")) {
    fmt::print("we have a better version of {}\n", id);
    fname = makePathForId(id, "improvdocs");
  }
  else
    fname = makePathForId(id);
  if(version)
    fname += "." + to_string(version);
  string ret = getContentsOfFile(fname);
  if(ret.empty())
     throw runtime_error("Unable to get raw document from "+fname+": "+string(strerror(errno)));
  return ret;
}

struct VoteResult
{
  set<string> voorpartij, tegenpartij, nietdeelgenomenpartij;
  int voorstemmen=0, tegenstemmen=0, nietdeelgenomen=0;
};

static string getPartyFromNumber(SQLiteWriter& sqlw, int nummer, bool addOoit=true)
{
  auto party = sqlw.queryT("select afkorting, persoon.functie from Persoon,fractiezetelpersoon,fractiezetel,fractie where persoon.nummer=? and  persoonid=persoon.id and fractiezetel.id=fractiezetelpersoon.fractiezetelid and fractie.id=fractiezetel.fractieid order by fractiezetelpersoon.van desc limit 1", {nummer});
  if(party.empty())
    return "";

  if(addOoit && get<string>(party[0]["functie"]) != "Tweede Kamerlid")
    return "Ooit " +std::get<string>(party[0]["afkorting"])+ " kamerlid";
  else
    return std::get<string>(party[0]["afkorting"]);
}

bool getVoteDetail(SQLiteWriter& sqlw, const std::string& besluitId, VoteResult& vr)
{
  // er is een mismatch tussen Stemming en Persoon, zie https://github.com/TweedeKamerDerStaten-Generaal/OpenDataPortaal/issues/150
  // dus we gebruiken die tabel maar niet hier
  auto votes = sqlw.queryT("select persoonId,soort,actorFractie,fractieGrootte,actorNaam from Stemming where besluitId=?", {besluitId});
  if(votes.empty())
    return false;
  //  cout<<"Got "<<votes.size()<<" votes for "<<besluitId<<endl;
  bool hoofdelijk = false;
  if(!get<string>(votes[0]["persoonId"]).empty()) {
    //fmt::print("Hoofdelijke stemming!\n");
    hoofdelijk=true;
  }
  
  for(auto& v : votes) {
    string soort = get<string>(v["soort"]);
    string partij = get<string>(v["actorFractie"]);
    int zetels = get<int64_t>(v["fractieGrootte"]);
    if(soort == "Voor") {
      if(hoofdelijk) {
	vr.voorstemmen++;
	vr.voorpartij.insert(get<string>(v["actorNaam"]));
      }
      else {
	vr.voorstemmen += zetels;
	vr.voorpartij.insert(partij);
      }
    }
    else if(soort == "Tegen") {
      if(hoofdelijk) {
	vr.tegenstemmen++;
	vr.tegenpartij.insert(get<string>(v["actorNaam"]));
      }
      else {
	vr.tegenstemmen += zetels;
	vr.tegenpartij.insert(partij);
      }
    }
    else if(soort=="Niet deelgenomen") {
      if(hoofdelijk) {
	vr.nietdeelgenomen++;
	vr.nietdeelgenomenpartij.insert(get<string>(v["actorNaam"]));
      }
      else {
	vr.nietdeelgenomen+= zetels;
	vr.nietdeelgenomenpartij.insert(partij);
      }
    }
  }
  return true;
}

auto getBesluitenFromZaak(auto& sqlw, const std::string& nummer)
{
  auto besluiten = packResultsJson(sqlw->queryT("select substr(datum,0,17) datum, besluit.id,besluit.status, stemmingsoort,tekst from zaak,besluit,agendapunt,activiteit where zaak.nummer=? and besluit.zaakid = zaak.id and agendapunt.id=agendapuntid and activiteit.id=agendapunt.activiteitid and besluit.status not in('Voorstel') and tekst != 'Ingediend' order by datum desc", {nummer}));
  
  for(auto& b : besluiten) {
    string datum = b["datum"];
    if(datum.size() > 10)
      datum[10] = ' ';
    b["datum"] = datum;
    VoteResult vr;
    if(getVoteDetail(sqlw.get(), b["id"], vr)) {
      b["voorpartij"] = vr.voorpartij;
      b["tegenpartij"] = vr.tegenpartij;
      b["nietdeelgenomenpartij"] = vr.nietdeelgenomenpartij;
      b["voorstemmen"] = vr.voorstemmen;
      b["tegenstemmen"] = vr.tegenstemmen;
      b["nietdeelgenomenstemmen"] = vr.nietdeelgenomen;
    }
  }
  return besluiten;
};


// this processes .odt from officielepublicaties and turns it into HTML
std::string getBareHtmlFromExternal(const std::string& id)
{
  if(id.find_first_of("./") != string::npos)
    throw runtime_error("external id contained illegal characters");

  if(haveExternalIdFile(id, "opcache", ".html")) {
    string ret = getContentsOfFile(makePathForExternalID(id, "opcache", ".html"));
    if(!ret.empty()) {
      fmt::print("Got cache hit for external content {}!\n", id);
      return ret;
    }
  }

  string command = fmt::format("pandoc -f odt op/{}/{}.odt -t html --embed-resources -t html",
			       getSubdirForExternalID(id),
			       id);
  FILE* pfp = popen(command.c_str(), "r");
  if(!pfp)
    throw runtime_error("Unable to perform conversion for '"+command+"': "+string(strerror(errno)));
  
  shared_ptr<FILE> fp(pfp, pclose);
  char buffer[4096];
  string ret;
  for(;;) {
    int len = fread(buffer, 1, sizeof(buffer), fp.get());
    if(!len)
      break;
    ret.append(buffer, len);
  }
  if(ferror(fp.get()))
    throw runtime_error("Unable to perform odt to html: "+string(strerror(errno)));

  string rsuffix ="."+to_string(getRandom64());
  string oname = makePathForExternalID(id, "opcache", ".html", true);
  {
    auto out = fmt::output_file(oname+rsuffix);
    out.print("{}", ret);
  }
  if(rename((oname+rsuffix).c_str(), (oname).c_str()) < 0) {
    int t = errno;
    unlink((oname+rsuffix).c_str());
    fmt::print("Rename of cached ODT->HTML failed: {}\n", strerror(t));
  }
  
  return ret;
}


auto getVerslagen(SQLiteWriter& sqlw, int days)
{
  string f = fmt::format("{:%Y-%m-%d}", fmt::localtime(time(0) - days*86400));
  auto verslagen = sqlw.queryT("select * from vergadering,verslag where verslag.vergaderingid=vergadering.id and datum > ? and status != 'Casco' order by datum desc, verslag.updated desc", {f});
  
  set<string> seen;
  decltype(verslagen) tmp;
  for(auto& v: verslagen) {
    string vid = get<string>(v["vergaderingId"]);
    if(seen.count(vid))
      continue;
    string datum = get<string>(v["datum"]);
    datum.resize(10);
    v["datum"] = datum;
    string aanvangstijd = get<string>(v["aanvangstijd"]);
    v["aanvangstijd"] = aanvangstijd.substr(11, 5);
    tmp.push_back(v);
    
    seen.insert(vid);
  }
  sort(tmp.begin(), tmp.end(), [](auto&a, auto&b)
  {
    return std::tie(get<string>(a["datum"]), get<string>(a["aanvangstijd"])) >
      std::tie(get<string>(b["datum"]), get<string>(b["aanvangstijd"]));
  });
  return tmp;
}

auto getConsultaties(SQLiteWriter& sqlw, int days)
{
  string f = fmt::format("{:%Y-%m-%d}", fmt::localtime(time(0) - days*86400));
  auto ics = sqlw.queryT("select startdatum datum, retrievalTime bijgewerkt, * from ICEntry where startdatum > ? order by startdatum desc, rowid desc", {f});
  return ics;
}


string onderwerpToFilename(const std::string& onderwerp)
{
  string ret = onderwerp;
  for(auto& c: ret) {
    if(isalnum(c))
      continue;
    else c='-';
  }
  return ret;
}

struct Stats
{
  atomic<uint64_t> hits = 0;
  atomic<uint64_t> etagHits = 0;
  atomic<uint64_t> searchUsec = 0;
  atomic<uint64_t> http2xx = 0;
  atomic<uint64_t> http3xx = 0;
  atomic<uint64_t> http4xx = 0;
  atomic<uint64_t> http5xx = 0;
  atomic<uint64_t> usec = 0;
  array<atomic<uint64_t>, 12> lats;
} g_stats;


time_t g_starttime;

int main(int argc, char** argv)
{
  setenv("TZ", "/usr/share/zoneinfo/Europe/Amsterdam", 1); // POSIX-specific
  g_starttime = time(0);
  
  argparse::ArgumentParser args("tkserv", "0.0");

  args.add_argument("port").help("Port number to use").default_value(8089);
  args.add_argument("root").help("Directory containing static assets").default_value("./html/");
  args.add_argument("--rnd-admin-password").help("Create admin user if necessary, and set a random password").default_value(string(""));
  args.add_argument("--smtp-server").help("IP address or address:port of SMTP smart host").default_value("10.0.0.2");
  args.add_argument("--sender-email").help("From address of email we send").default_value("opentk@hubertnet.nl");
  args.add_argument("--base-url").help("URL of this instance without trailing slash, for use in email").default_value("https://berthub.eu/tkconv");
  args.add_argument("--dev").help("Increase SQLite log verbosity").flag();
  try {
    args.parse_args(argc, argv);
  }
  catch (const std::runtime_error& err) {
    std::cout << err.what() << std::endl << args;
    std::exit(1);
  }

  if (args["--dev"] == true) {
    sqlite3_config(SQLITE_CONFIG_LOG, +[](void *, int iErrCode, const char *zMsg) {
      std::cout << "SQLite: " << zMsg << " (" << iErrCode << ")" << std::endl;
    }, nullptr);
  }

  ThingPool<SQLiteWriter> tp("tk.sqlite3", SQLWFlag::ReadOnly);
  tp.setInit([](SQLiteWriter& sqlw) {
    sqlw.query("ATTACH DATABASE 'oo.sqlite3' as oo");
    sqlw.query("ATTACH DATABASE 'ic.sqlite3' as ic");
  });
  
  signal(SIGPIPE, SIG_IGN); // every TCP application needs this
  SQLiteWriter userdb("user.sqlite3",
		      {
			{"users", {{"user", "PRIMARY KEY"}, {"email", "collate nocase"}}},
			{"sessions", {{"user", "NOT NULL REFERENCES users(user) ON DELETE CASCADE"}}},
			{"scanners", {{"userid", "NOT NULL REFERENCES users(user) ON DELETE CASCADE"}}}
		      }
		      );

  try {
    userdb.query("create index if not exists timsiidx on users(timsi)");
    userdb.query("create index IF NOT EXISTS sentscanneridx on sentNotification(scannerId)");
  }
  catch(...){}
    
  
  std::mutex userdblock;
  LockedSqw ulsqw{userdb, userdblock};
  
  SimpleWebSystem sws(tp, ulsqw);
  sws.d_svr.set_keep_alive_max_count(1); 
  sws.d_svr.set_keep_alive_timeout(1);
  sws.standardFunctions();
  addTkUserManagement(sws, args.get<string>("--smtp-server"), args.get<string>("--sender-email"), args.get<string>("--base-url"));
  
  
  if(args.is_used("--rnd-admin-password")) {
    bool changed=false;
    string pw = getLargeId();

    try {
      if(sws.d_users.userHasCap("admin", Capability::Admin)) {
        cout<<"Admin user existed already, updating password to: "<< pw << endl;
        sws.d_users.changePassword("admin", pw);
        changed=true;
      }
    }
    catch(...) {
    }

    if(!changed) {
      fmt::print("Creating user admin with password: {}\n", pw);
      sws.d_users.createUser("admin", pw, "", true);
    }
    if(args.get<string>("rnd-admin-password") != "continue")
      return EXIT_SUCCESS;
  }
  
  // hoe je de fractienaam krijgt bij een persoonId:
  //  select f.afkorting from FractieZetelPersoon fzp,FractieZetel fz,Fractie f, Persoon p where fzp.fractieZetelId = fz.id and fzp.persoonId = p.id and p.id = ?

  createSiteMapHandlers(sws, tp);
  
  sws.d_svr.Get("/getraw/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.path_params.at("nummer"); // 2023D41173
    cout<<"getraw nummer: "<<nummer<<endl;
    time_t version = atol(req.get_param_value("version").c_str());
    
    string id, onderwerp, contentType;
    auto sqlw = tp.getLease();
    auto ret=sqlw->queryT("select * from Document where nummer=? order by rowid desc limit 1", {nummer});

    if(ret.empty()) {
      ret = sqlw->queryT("select * from Verslag where id=? order by rowid desc limit 1", {nummer});
      if(ret.empty()) {
        res.set_content(fmt::format("Could not find a Verslag with id {}", id), "text/plain");
        return;
      }
      id=nummer;
    }
    else {
      id = get<string>(ret[0]["id"]);
      onderwerp = eget(ret[0], "onderwerp");
      contentType = eget(ret[0], "contentType");
    }

    
    sqlw.release();

    if(version) {
      string path = makePathForId(id, "docs", "."+to_string(version));
      cout<<path<<endl;
      if(isPDF(path))
	contentType = "application/pdf";
      else
	contentType = "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
      cout<<"Set contentType to "<<contentType<<endl;
    }
    
    if(!onderwerp.empty()) {
      string fname=nummer+"-"+onderwerpToFilename(onderwerp);
      if(contentType =="application/vnd.openxmlformats-officedocument.wordprocessingml.document")
	fname+=".docx";
      else if(contentType=="application/pdf")
	fname += ".pdf";
      res.set_header("Content-Disposition",  fmt::format("inline; filename=\"{}\"", fname));
    }
    string content = getRawDocument(id, version);

    res.set_content(content, contentType);
  });

  sws.d_svr.Get("/getrawoo/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.path_params.at("nummer"); 
    cout<<"getrawoo nummer: "<<nummer<<endl;
    SQLiteWriter oo("oo.sqlite3", SQLWFlag::ReadOnly);
    auto ret=oo.queryT("select * from OODocument where id=?", {nummer});

    if(ret.empty()) {
      res.set_content(fmt::format("Could not find a OODocument with id {}", nummer), "text/plain");
      res.status = 404;
      return;
    }
    // ok it exists in the database
    string fname;
    if(haveExternalIdFile(nummer, "improvoo", ".pdf")) {
      fname = makePathForExternalID(nummer, "improvoo", ".pdf", false);
    }
    else 
      fname = makePathForExternalID(nummer, "oo", ".pdf", false);
    
    string content = getContentsOfFile(fname);
    res.set_content(content, "application/pdf");
  });

  sws.d_svr.Get("/getrawic/:id/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id=req.path_params.at("id"); 
    string nummer=req.path_params.at("nummer");
    // database should protect us against this, but what if internetconsultatie.nl turns evil
    if(id.find('.') != string::npos || nummer.find('.') != string::npos)
      return;
    cout<<"getrawic id: "<<id<<", nummer: "<<nummer<<endl;

    auto ret=tp.getLease()->queryT("select * from ICDocument where entryid=? and nummer=? order by rowid desc limit 1", {id, nummer});

    if(ret.empty()) {
      res.set_content(fmt::format("Could not find a ICDocument with id {} nummer {}", id, nummer), "text/plain");
      res.status = 404;
      return;
    }
    // ok it exists in the database
    string fname= makePathForExternalID(id+"-"+nummer, "ic", ".pdf", false);
    
    string content = getContentsOfFile(fname);
    res.set_content(content, "application/pdf");
  });

  
  sws.d_svr.Get("/personphoto/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.path_params.at("nummer"); // 1234
    cout<<"persoon nummer: "<<nummer<<endl;
    auto ret=tp.getLease()->queryT("select * from Persoon where nummer=? order by rowid desc limit 1", {nummer});

    if(ret.empty()) {
      res.status = 404;
      res.set_content("No such persoon", "text/plain");
      return;
    }
    string id = get<string>(ret[0]["id"]);
    string content = getReasonableJPEG(id);
    res.set_content(content, "image/jpeg");
  });


  
  // officiele publicatie redirect
  sws.d_svr.Get("/op/:extid", [&tp](const httplib::Request &req, httplib::Response &res) {
    string extid=req.path_params.at("extid"); 
    auto docs = tp.getLease()->queryT("select nummer from documentversie,document where externeidentifier=? and documentversie.documentid=document.id", {extid});
    if(docs.empty()) {
      res.status = 404;
      res.set_content(fmt::format("No such external identifier {}", extid), "text/plain");
      return;
    }
    string dest = get<string>(docs[0]["nummer"]);
    res.status = 301;
    res.set_header("Location", "../document.html?nummer="+dest);
  });


  /* this is because the officiele publicatie odp versions of documents now contain relative links to
     kamerstukdossiers as dossier/12345-xv - here we catch such relative links and forward them to the right place */ 
  sws.d_svr.Get("/dossier/:id", [&tp](const httplib::Request &req, httplib::Response &res) {
    string dossierid=req.path_params.at("id");
    int nummer = atoi(dossierid.c_str());
    string toevoeging;
    if(auto pos = dossierid.find('-'); pos != string::npos) {
      toevoeging=dossierid.substr(pos+1);
      if(auto pos2 = toevoeging.find_first_of("./&?<> ") ; pos2 != string::npos) {
	res.status = 404;
	res.set_content(fmt::format("Ongeldige link", nummer), "text/plain");
	return;
      }
    }
      
    auto docs = tp.getLease()->queryT("select count(1) c from kamerstukdossier where nummer=? and toevoeging=?", {nummer, toevoeging});
    if(docs.empty() || iget(docs[0], "c")==0) {
      res.status = 404;
      res.set_content(fmt::format("Er is geen kamerstukdossier met nummer {} en toevoeging {}", nummer, toevoeging), "text/plain");
      return;
    }
    res.status = 301;
    res.set_header("Location", "../ksd.html?ksd="+to_string(nummer)+"&toevoeging="+toevoeging);
  });

  sws.d_svr.Get("/jarig-vandaag", [&tp](const httplib::Request &req, httplib::Response &res) {
    string f = fmt::format("{:%%-%m-%d}", fmt::localtime(time(0)));
    auto sqlw = tp.getLease();
    auto jarig = packResultsJson(sqlw->queryT("select geboortedatum,roepnaam,initialen,tussenvoegsel,achternaam,afkorting,persoon.nummer from Persoon,fractiezetelpersoon,fractiezetel,fractie where geboortedatum like ? and persoon.functie ='Tweede Kamerlid' and  persoonid=persoon.id and fractiezetel.id=fractiezetelpersoon.fractiezetelid and fractie.id=fractiezetel.fractieid order by achternaam, roepnaam", {f}));
    res.set_content(jarig.dump(), "application/json");
    return;
  });

  sws.d_svr.Get("/commissie/:id", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id = req.path_params.at("id");
    auto sqlw = tp.getLease();
    nlohmann::json j = nlohmann::json::object();

    auto comm = sqlw->queryT("select Commissie.naam, commissie.afkorting cafkorting from Commissie where id=?", {id});
    if(comm.empty())
      return;
    j["commissie"] = packResultsJson(comm)[0];
    
    j["leden"] = packResultsJson(sqlw->queryT("select Commissie.naam, commissie.afkorting cafkorting, commissiezetel.gewicht, CommissieZetelVastPersoon.functie cfunctie, persoon.*, fractie.afkorting fafkorting from Commissie,CommissieZetel,CommissieZetelVastPersoon, Persoon,fractiezetelpersoon,fractiezetel,fractie where Persoon.id=commissiezetelvastpersoon.PersoonId and CommissieZetel.commissieId = Commissie.id and CommissieZetelVastpersoon.CommissieZetelId = commissiezetel.id and fractiezetel.id=fractiezetelpersoon.fractiezetelid and fractie.id=fractiezetel.fractieid and fractiezetelpersoon.persoonId = Persoon.id and commissie.id=? and fractie.datumInactief='' and fractiezetelpersoon.totEnMet='' and CommissieZetelVastPersoon.totEnMet='' order by commissiezetel.gewicht", {id})); 

    j["zaken"] = packResultsJson(sqlw->queryT("select * from ZaakActor,Zaak where commissieId=? and Zaak.id=ZaakActor.zaakid order by gestartOp desc limit 20", {id}));
    string dlim = getDateDBFormat(time(0)-30*86400); // 30 days before, ordered in ascending order
    j["activiteiten"] = packResultsJson(sqlw->queryT("select Activiteit.*, 'Voortouwcommissie' as relatie from Activiteit,Commissie where commissie.id=? and voortouwnaam like commissie.naam  and datum > ? union all select Activiteit.*, relatie from ActiviteitActor,Activiteit where commissieId=? and Activiteit.id=ActiviteitActor.activiteitid and datum > ? order by datum asc limit 50", {id, dlim, id, dlim}));
		   
    res.set_content(j.dump(), "application/json");    
  });
  
  sws.d_svr.Get("/persoon.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    int nummer = atoi(req.get_param_value("nummer").c_str());
    auto sqlw = tp.getLease();
    auto lid = packResultsJson(sqlw->queryT("select * from Persoon where persoon.nummer=?", {nummer}));
    if(lid.empty()) {
      res.status=404;
      res.set_content("Geen kamerlid met nummer "+to_string(nummer), "text/plain");
      return;
    }

    lid[0]["afkorting"] = getPartyFromNumber(sqlw.get(), nummer);
    string persoonId = lid[0]["id"];
    nlohmann::json j = nlohmann::json::object();
    j["meta"] = lid[0];

    auto zaken = packResultsJson(sqlw->queryT("select substr(zaak.gestartOp,0,11) gestartOp, zaak.onderwerp, zaak.nummer, zaak.id, zaak.soort from zaakactor,zaak where persoonid=? and relatie='Indiener' and zaak.id=zaakid order by gestartop desc, nummer desc", {persoonId}));

    j["moties"] = nlohmann::json::array();
    j["zaken"] = nlohmann::json::array();

    for(auto& z: zaken) {
      z["aangenomen"]="";
      z["docs"] = packResultsJson(sqlw->queryT("select soort from link,document where link.naar=? and category='Document' and document.id=link.van order by datum", {(string)z["id"]}));

      auto besluiten = packResultsJson(sqlw->queryT("select datum, besluit.id,stemmingsoort,tekst from zaak,besluit,agendapunt,activiteit where zaak.nummer=? and besluit.zaakid = zaak.id and agendapunt.id=agendapuntid and activiteit.id=agendapunt.activiteitid order by datum asc", {(string)z["nummer"]}));

      for(auto& b : besluiten) {
	z["aangenomen"]=b["tekst"];
      }

      if(z["soort"]=="Motie")
	j["moties"].push_back(z);
      else
	j["zaken"].push_back(z);
    }

    auto gesproken = packResultsJson(sqlw->queryT("select vergaderingspreker.vergaderingid, substr(datum,0,11) datum,soort,zaal,titel,round(1.0*sum(seconden)/60,1) as minuten from VergaderingSpreker,VergaderingSprekerTekst,Persoon,Vergadering where vergadering.id=vergaderingspreker.vergaderingid and Persoon.id=vergaderingspreker.persoonId and persoon.nummer=? and vergaderingsprekertekst.persoonId = Persoon.id and vergaderingsprekertekst.vergaderingid = vergaderingspreker.vergaderingid group by 1 order by datum desc", {nummer}));
    for(auto& g : gesproken) {
      double mins = (double)g["minuten"];
      string minuten = fmt::sprintf("%.1f", mins);
      replaceSubstring(minuten, ".", ",");
      g["minuten"] = minuten;
    }
    
    j["gesproken"] = gesproken;

    j["activiteiten"] = packResultsJson(sqlw->queryT("select substr(activiteit.datum, 0, 11) datum, activiteit.onderwerp, activiteit.nummer, activiteit.voortouwNaam, activiteit.soort from ActiviteitActor,activiteit,persoon where persoon.nummer=? and activiteit.id=activiteitid and activiteitactor.persoonid = persoon.id order by datum desc", {nummer}));

    j["geschenken"] = packResultsJson(sqlw->queryT("select persoongeschenk.id, datum, substr(persoongeschenk.bijgewerkt,0,11) bijgewerkt, omschrijving from PersoonGeschenk,Persoon where persoon.id=persoonid and nummer=? order by gewicht", {nummer}));

    j["toezeggingen"] = packResultsJson(sqlw->queryT("select substr(toezegging.datum, 0,11) datum, ministerie, tekst, activiteit.nummer, activiteit.voortouwAfkorting, toezegging.nummer tnummer from toezegging, activiteit where activiteit.id = activiteitId and persoonId = ? and toezegging.status != 'Voldaan' order by toezegging.datum" , {persoonId}));

    j["openvragen"] = packResultsJson(sqlw->queryT("select substr(openvragen.gestartOp, 0, 11) sdatum, aantal, openvragen.* from openvragen,zaakactor,zaak,persoon left join SchriftelijkeVraagStat on SchriftelijkeVraagStat.documentNummer = openvragen.docunummer  where persoon.id=persoonid and zaak.id = openvragen.id and zaak.id = zaakactor.zaakid and relatie='Indiener' and persoon.id=? order by sdatum asc", {persoonId}));

    inja::Environment e;
    e.set_html_autoescape(true);
    
    res.set_content(e.render_file("./partials/persoon.html", j), "text/html");
    return;
  });

  sws.wrapGet({}, "/mijn.html", [&tp](auto& cr) {
    nlohmann::json data;

    inja::Environment e;
    e.set_html_autoescape(true);
    // need to get timsi somehow
    auto timsi = cr.lsqw.query("select timsi from users where user=?", {cr.user});
    if(timsi.size()==1) {
      data["timsi"] = eget(timsi[0], "timsi");
    }


    return make_pair<string,string>(e.render_file("./partials/mijn.html", data), "text/html");
  });

  

  sws.wrapGet({}, "/search.html", [&tp](auto& cr) {
    string q = cr.req.get_param_value("q");
    nlohmann::json data;
    data["q"] = urlEscape(q);
    data["h"] = htmlEscape(q);
    inja::Environment e;
    e.set_html_autoescape(false); // !!
      
    return make_pair<string,string>(e.render_file("./partials/search.html", data), "text/html");
  });


  sws.wrapGet({}, "/personen.html", [&tp](auto& cr) {
    nlohmann::json data;

    auto personen = packResultsJson(tp.getLease()->queryT(R"(select min(van) voorheteerst, titels, persoon.nummer, roepnaam,tussenvoegsel,achternaam,json_group_array(distinct(afkorting)) fracties from persoon,fractiezetelpersoon,fractiezetel,fractie where  fractiezetelpersoon.persoonid = persoon.id and fractiezetelpersoon.fractiezetelid = fractiezetel.id and fractie.id=fractiezetel.fractieid group by persoon.id order by achternaam,roepnaam)"));

    for(auto& p : personen) {
      nlohmann::json a =  nlohmann::json::parse((string)p["fracties"]);
      p["fracties"] = a;
    }
    data["data"] = personen;
    
    inja::Environment e;
    e.set_html_autoescape(true); 
      
    return make_pair<string,string>(e.render_file("./partials/personen.html", data), "text/html");
  });

  sws.d_svr.Get("/ic.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id = req.get_param_value("id");
    auto sqlw = tp.getLease();

    auto rows =sqlw->queryT("select * from ICEntry where id=?", {id});
    if(rows.empty()) {
      res.status=404;
      res.set_content("Geen internetconsultatie met id "+id, "text/plain");
      return; 
    }
    nlohmann::json data;


    
    data["meta"] = packResultsJson(rows)[0];
    nlohmann::json j= nlohmann::json::parse((string)data["meta"]["departementen"]);
    data["meta"]["deps"]=j;
    
    auto docs = sqlw->queryT("select * from ICDocument where entryid=?", {id});
    data["docs"]=packResultsJson(docs);

    inja::Environment e;

    res.set_content(e.render_file("./partials/ic.html", data), "text/html");
  });

  sws.d_svr.Get("/icdoc.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id = req.get_param_value("id");
    string nummer = req.get_param_value("nummer");
    auto sqlw = tp.getLease();

    auto rows =sqlw->queryT("select *,ICDocument.titel as dtitel,ICEntry.titel as ititel from ICEntry, ICDocument where id=? and nummer=? and ICDocument.entryId=ICentry.id", {id, nummer});
    if(rows.empty()) {
      res.status=404;
      res.set_content("Geen document met id "+id+" en nummer " +nummer, "text/plain");
      return; 
    }
    nlohmann::json data;
    data["meta"] = packResultsJson(rows)[0];

    auto otherdocs = sqlw->queryT("select * from ICDocument where entryid=? and nummer != ?", {id, nummer});
    data["otherdocs"]=packResultsJson(otherdocs);

    inja::Environment e;

    res.set_content(e.render_file("./partials/icdoc.html", data), "text/html");
  });

  
  sws.wrapGet({}, "/ics.html", [&tp](auto& cr) {
    nlohmann::json data;
    auto sqlw = tp.getLease();
    auto ics = sqlw->queryT("select * from ICentry order by startdatum desc, retrievalTime desc limit 280");

    data["ics"] = packResultsJson(ics);
    for(auto& di : data["ics"]) {
      nlohmann::json j= nlohmann::json::parse((string)di["departementen"]);
      di["deps"] = j;
      
      string rt = di["retrievalTime"];
      if(rt.size() > 10)
	rt[10]=' ';
      di["retrievalTime"] = rt;
    }
    inja::Environment e;
    
    return make_pair<string,string>(e.render_file("./partials/ics.html", data), "text/html");
    
    
  });
  
  sws.wrapGet({}, "/oods.html", [&tp](auto& cr) {
    nlohmann::json data;

    /*
      Selection criteria:
      * Everything!
      * All ministries (default yes)
      * Eerste Kamer (default yes)
      * Tweede Kamer (default no)
      * Specifiek gemeentes, specific provincies, specific waterschappen
     */
    string selector = "( 1 ";
    // ="verantwoordelijke != 'Tweede Kamer' and verantwoordelijke not like 'Gemeente %' and verantwoordelijke not like 'provincie %'";

    auto c = [&cr](const auto& val) {
      return cr.req.get_param_value(string("want")+val)=="true";
    };
    
    if(c("Alles"))
      ;
    else {
      selector = "( 0 ";
      if(c("Ministeries")) 
	selector +=  " OR verantwoordelijke like 'Ministerie v%'";
      else {
	map<string,string> mappings= {
	  {"AZ", "ministerie van Algemene Zaken"},
	  {"BUZA", "ministerie van Buitenlandse Zaken"},
	  {"BZK", "ministerie van Binnenlandse Zaken en Koninkrijksrelaties"},
	  {"DEF", "ministerie van Defensie"},
	  {"EZK", "ministerie van Economische Zaken en Klimaat"},
	  {"FIN", "ministerie van Financiën"},
	  {"IEW", "ministerie van Infrastructuur en Waterstaat"},
	  {"JEV", "ministerie van Justitie en Veiligheid"},
	  {"LVVN", "ministerie van Landbouw, Visserij, Voedselzekerheid en Natuur"},
	  {"OCW", "ministerie van Onderwijs, Cultuur en Wetenschap"},
	  {"SZW", "ministerie van Sociale Zaken en Werkgelegenheid"},
	  {"VRO", "ministerie van Volkshuisvesting en Ruimtelijke Ordening"},
	  {"VWS", "ministerie van Volksgezondheid, Welzijn en Sport"}
	  
	};
	for(const auto& [afko, full] : mappings) {
	  if(c(afko)) 
	    selector += "OR verantwoordelijke = '"+full+"'";
	}
      }
      if(c("EersteKamer")) 
	selector +=  " OR verantwoordelijke = 'Eerste Kamer'";
      if(c("WOO")) 
      	selector +=  " OR titel like '%WOO-%' OR titel like '%WOO '";
      if(c("Onbekend"))
	 selector +=  " OR verantwoordelijke = 'Onbekend'";
    }
    selector +=")";

    selector += " and documentsoorten not like '%Kamerbrief%'";
    
    cout<<"Selector: "<<selector<<endl;
    
    SQLiteWriter sqlw("oo.sqlite3", SQLWFlag::ReadOnly);
    // and documentsoorten not like '%kamerbrief%'
    auto oodst = sqlw.queryT("select openbaarmakingsdatum,id,replace(verantwoordelijke, 'ministerie van ', '') verantwoordelijke,mutatiedatumtijd, titel,bestandsid,informatiecategorieen from OODocument where "+selector+" and brondocument=''  and documentsoorten not like '%Kamervraag%' order by 1 desc,mutatiedatumtijd desc limit 300");


    int nummissing=erase_if(oodst, [](auto &d) {
      bool ret = !haveExternalIdFile(eget(d, "id"), "oo", ".pdf");
      if(ret) {
	cout<<"Missing: "<< eget(d,"id")<<", "<<eget(d, "titel")<<endl;
      }
      return ret;
    });
    cout<<"Removed "<<nummissing<<" because no file"<<endl;
    auto oods = packResultsJson(oodst);
    
    bulkEscape(data);
    bulkEscape(oods);
    
    for(auto& d: oods) {
      string ddt = d["mutatiedatumtijd"];
      ddt.resize(16);

      struct tm tm={};
      strptime(ddt.c_str(), "%Y-%m-%dT%H:%M:%S", &tm);
      time_t then = timegm(&tm);
      d["mutatiedatumtijd"] = fmt::format("{:%Y-%m-%d&nbsp;%H:%M}", fmt::localtime(then));
    }

    
    data["oods"]=oods;
    
    inja::Environment e;
    e.set_html_autoescape(false); 
    
    return make_pair<string,string>(e.render_file("./partials/oods.html", data), "text/html");
  });

  
  sws.d_svr.Get("/toezegging.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    /* CREATE TABLE Toezegging ('id' TEXT PRIMARY KEY, 'skiptoken' INT,
    "nummer" TEXT, "tekst" TEXT,
    "kamerbriefNakoming" TEXT,  <-- nummer, link
    "bijgewerkt" TEXT, "datum" TEXT,
    "ministerie" TEXT, 
    "status" TEXT,
    "datumNakoming" TEXT,
    "activiteitId" TEXT,  <- link
    "fractieId" TEXT, <- link
    "persoonId" TEXT, <- link
    "naamToezegger" TEXT,
    "updated" TEXT) STRICT;
    */

    
    string nummer = req.get_param_value("nummer");
    nlohmann::json z = nlohmann::json::object();
    auto sqlw = tp.getLease();
    auto toez = sqlw->queryT("select toezegging.nummer tnummer, substr(toezegging.datum, 0, 11) tdatum, document.nummer dnummer, document.onderwerp donderwerp, substr(document.datum, 0, 11) ddatum, activiteit.onderwerp aonderwerp, activiteit.nummer anummer, substr(activiteit.datum, 0, 11) adatum, persoon.nummer pnummer, * from Toezegging,Activiteit left join Persoon on Persoon.id=Toezegging.persoonId left join Fractie on fractieid=fractie.id left join Document on Document.nummer = kamerbriefNakoming where Activiteit.id = activiteitId and Toezegging.nummer=?", {nummer});
    
    if(toez.empty()) {
      res.status = 404;
      return;
    }
    nlohmann::json data; 
    inja::Environment e;
    e.set_html_autoescape(true);
    
    data["toez"]=packResultsJson(toez)[0];
    if(data["toez"]["pnummer"] != "")
      data["toez"]["pfractie"] = getPartyFromNumber(sqlw.get(), (int)data["toez"]["pnummer"]);
	   
    res.set_content(e.render_file("./partials/toezegging.html", data), "text/html");
  });

  
  sws.d_svr.Get("/zaak.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer = req.get_param_value("nummer");
    nlohmann::json z = nlohmann::json::object();
    auto sqlw = tp.getLease();
    auto zaken = sqlw->queryT("select *, substr(gestartOp, 0, 11) gestartOp from zaak where nummer=?", {nummer});
    if(zaken.empty()) {
      res.status = 404;
      return;
    }
    z["zaak"] = packResultsJson(zaken)[0];
    string zaakid = z["zaak"]["id"];

    z["actors"] = packResultsJson(sqlw->queryT("select *,zaakactor.functie functie from zaakactor left join persoon on persoon.id = zaakactor.persoonid where zaakid=?", {zaakid}));

    // Multi: {"activiteit", "agendapunt", "gerelateerdVanuit", "vervangenVanuit"}
    // Hasref: {"activiteit", "agendapunt", "gerelateerdVanuit", "kamerstukdossier", "vervangenVanuit"}

    z["activiteiten"] = packResultsJson(sqlw->queryT("select * from Activiteit,Link where Link.van=? and Activiteit.id=link.naar order by datum desc", {zaakid}));
    z["agendapunten"] = packResultsJson(sqlw->queryT("select Agendapunt.* from Agendapunt,Link where Link.van=? and Agendapunt.id=link.naar", {zaakid}));
    for(auto &d : z["agendapunten"]) {
      d["activiteit"] = packResultsJson(sqlw->queryT("select *, substr(aanvangstijd, 0, 17) aanvangstijd from Activiteit where id=?", {(string)d["activiteitId"]}))[0];
      string aanv = d["activiteit"]["aanvangstijd"];
      if(aanv.size()> 10)
	aanv[10]=' ';
      d["activiteit"]["aanvangstijd"]=aanv;
    }
    auto& ap = z["agendapunten"];
    sort(ap.begin(), ap.end(),
	 [](const auto& a, const auto& b) {
	   return a["activiteit"]["aanvangstijd"] > b["activiteit"]["aanvangstijd"];
	 }
	 );
    z["gerelateerd"] = packResultsJson(sqlw->queryT("select * from Zaak,Link where Link.van=? and Zaak.id=link.naar and linkSoort='gerelateerdVanuit'", {zaakid}));
    z["vervangenVanuit"] = packResultsJson(sqlw->queryT("select * from Zaak,Link where Link.van=? and Zaak.id=link.naar and linkSoort='vervangenVanuit'", {zaakid}));
    z["vervangenDoor"] = packResultsJson(sqlw->queryT("select * from Zaak,Link where Link.naar=? and Zaak.id=link.van and linkSoort='vervangenVanuit'", {zaakid}));
    
    z["docs"] = packResultsJson(sqlw->queryT("select Document.*, substr(datum, 0, 11) datum from Document,Link where Link.naar=? and Document.id=link.van order by datum desc", {zaakid}));
    for(auto &d : z["docs"]) {
      string docid = d["id"];
      d["actors"] = packResultsJson(sqlw->queryT("select * from DocumentActor where documentId=?", {docid}));
    }

    z["kamerstukdossier"]= packResultsJson(sqlw->queryT("select * from kamerstukdossier where id=?",
							{(string)z["zaak"]["kamerstukdossierId"]}));

    z["besluiten"] = getBesluitenFromZaak(sqlw, nummer);

    set<string> seendocs;
    for(auto& d : z["docs"])
      seendocs.insert(d["nummer"]);
    
    SQLiteWriter ssqlw("tkindex.sqlite3", SQLWFlag::ReadOnly);
    ssqlw.query("ATTACH DATABASE 'tk.sqlite3' as meta");
    
    SearchHelper sh(ssqlw);
    auto sresults = sh.search(nummer, {"Document"});
    cout << "Got "<<sresults.size() << " search engine docs also mentioning "<<nummer<<endl;

    nlohmann::json adocs = nlohmann::json::array();
    for(auto& sr : sresults) {
      cout<<"\t"<< sr.nummer <<endl;
      if(!seendocs.count(sr.nummer)) {
	adocs.push_back({{"nummer", sr.nummer},
			 {"datum", sr.datum.substr(0,10)},
			 {"onderwerp", sr.onderwerp},
			 {"soort", sr.soort}
	  });
	cout<<"\t\tNew!\n";
      }
      else
	cout<<"\t\tKnown already\n";
    }
    z["adocs"] = adocs;
    // XXX agendapunt multi

    inja::Environment e;
    e.set_html_autoescape(true);
    
    res.set_content(e.render_file("./partials/zaak.html", z), "text/html");
  });    

  // these are internal tweedekamer links, which we catch here to make them work
  sws.d_svr.Get("/kst-([0-9]{5})(-[a-zA-Z0-9]{1,4})?-([0-9]{1,4})", [&tp](const httplib::Request &req, httplib::Response &res) {
    auto sqlw = tp.getLease();
    auto kstnum = atoi(req.matches[1].str().c_str());
    auto toevoeging = req.matches[2].str();
    auto volgnummer = atoi(req.matches[3].str().c_str());

    if(!toevoeging.empty())
      toevoeging = toevoeging.substr(1); // skip the - 
    
    fmt::print("kstnum {}, toevoeging {}, volgnummer {}\n", kstnum, toevoeging, volgnummer);
    auto sqlret = sqlw->queryT("select document.nummer num from document,kamerstukdossier where kamerstukdossierid=kamerstukdossier.id and kamerstukdossier.nummer=? and volgnummer=? and toevoeging=?",
			      {kstnum, volgnummer, toevoeging});
    if(sqlret.empty()) {
      res.set_content("No such kst", "text/plain");
      res.status = 404;
      return;

    }
    res.status = 301;
    res.set_header("Location", "./document.html?nummer="+eget(sqlret[0], "num"));
    res.set_content("Redirecting..", "text/plain");
  });

  
  sws.d_svr.Get("/activiteit/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.path_params.at("nummer"); // 2024A02517
    auto sqlw = tp.getLease();

    auto ret=sqlw->queryT("select Activiteit.*, Commissie.id as commissieId from Activiteit left join Commissie on (commissie.naam like voorTouwNaam OR commissie.afkorting like voortouwAfkorting) where Activiteit.nummer=? order by Activiteit.rowid desc limit 1", {nummer});
    
    if(ret.empty()) {
      res.set_content("Found nothing!!", "text/plain");
      return;
    }
    nlohmann::json r = nlohmann::json::object();
    r["meta"] = packResultsJson(ret)[0];
    string cnaam = r["meta"]["voortouwNaam"];
    if(!cnaam.empty())
      if(cnaam[0] == 'v')
	cnaam[0] = 'V';
    r["meta"]["voortouwNaam"]=cnaam;

    string activiteitId = r["meta"]["id"];

    auto persactors = sqlw->queryT("select ActiviteitActor.*, Persoon.nummer from ActiviteitActor left join Persoon on Persoon.id=ActiviteitActor.persoonId where activiteitId=? and activiteitactor.relatie='Deelnemer' order by volgorde", {activiteitId});
    auto comactors = sqlw->queryT("select ActiviteitActor.*, Commissie.id from ActiviteitActor left join Commissie on commissie.id=ActiviteitActor.commissieId where activiteitId=? and relatie like '%commissie%' order by volgorde", {activiteitId});
    
    r["persactors"] = packResultsJson(persactors);
    r["comactors"] = packResultsJson(comactors);
    auto zalen = packResultsJson(sqlw->queryT("select * from Reservering,Zaal where Reservering.activiteitId = ? and zaal.id = zaalId", {activiteitId}));
    string zaalnaam;
    if(!zalen.empty()) {
      zaalnaam = zalen[0]["naam"];
      r["zaal"] = zalen[0];
    }
    else
      r["zaal"]="";

    r["agendapunten"]= packResultsJson(sqlw->queryT("select * from Agendapunt where activiteitId = ? order by volgorde", {activiteitId}));

    
    for(auto& ap: r["agendapunten"]) {

      string noot = ap["noot"];
      std::regex style_re(" style=\"[^\"]*\"");
      ap["noot"] = std::regex_replace(noot, style_re, "");
      
      ap["docs"] = packResultsJson(sqlw->queryT("select Document.*, Kamerstukdossier.nummer kstnum from Document left join kamerstukdossier on kamerstukdossier.id = kamerstukdossierid where agendapuntid=?",
						{(string)ap["id"]}));
      ap["zdocs"] = packResultsJson(sqlw->queryT("select Document.*, Kamerstukdossier.nummer kstnum, Kamerstukdossier.toevoeging toevoeging from link,link link2,zaak,document left join kamerstukdossier on document.kamerstukdossierid=kamerstukdossier.id where link.naar=? and zaak.id=link.van and link2.naar = zaak.id and document.id=link2.van",  {(string)ap["id"]}));
    }

    r["docs"] = packResultsJson(sqlw->queryT("select Document.* from link,Document where linkSoort='Activiteit' and link.naar=? and Document.id=link.van", {activiteitId}));

    r["toezeggingen"] = packResultsJson(sqlw->queryT("select * from Toezegging where activiteitId=? order by nummer asc", {activiteitId}));
    
    try {
      string url = fmt::format("https://cdn.debatdirect.tweedekamer.nl/search?van={}&tot={}&sortering=relevant&vanaf=0&appVersion=10.34.1&platform=web&totalFormat=new",
			       ((string)r["meta"]["datum"]).substr(0,10),
			       ((string)r["meta"]["datum"]).substr(0,10));
      
      httplib::Client cli("https://cdn.debatdirect.tweedekamer.nl");
      cli.set_connection_timeout(1, 0); 
      cli.set_read_timeout(1, 0); 
      cli.set_write_timeout(1, 0); 
      
      fmt::print("Retrieving from {}\n", url);
      auto httpres = cli.Get(url);
      if(!httpres) {
	auto err = httpres.error();
	fmt::print("Oops retrieving from {} -> {}", url, httplib::to_string(err));
	res.set_content(r.dump(), "application/json");
	return;
      }
      nlohmann::json j = nlohmann::json::parse(httpres->body);
      cout<<j.dump()<<endl;
      //    cout<<httpres->body<<endl;
      string videourl;
      cout<<"onderwerp: "<<(string)(r["meta"]["onderwerp"])<<endl;
      cout<<"datum: "<<(string)(r["meta"]["datum"])<<endl;
      cout<<"tijd: "<<(string)(r["meta"]["aanvangstijd"])<< " - " <<(string)(r["meta"]["eindtijd"])<<endl;
      // tijd: 2024-09-10T16:15:00 - 2024-09-10T16:50:00
      if(zaalnaam.empty())
	zaalnaam = "Plenaire zaal";
      cout<<"zaal: "<<zaalnaam<<endl;
      //    cout <<j["hits"]["hits"].dump()<<endl;
      
      /*
	"startsAt": "2024-09-17T13:00:00+0200",
	"endsAt": "2024-09-17T14:00:00+0200",
	"startedAt": "2024-09-17T13:24:08+0200",
	"endedAt": "2024-09-17T13:43:37+0200",
      */

      time_t tkmidtstamp = (getTstamp((string)(r["meta"]["aanvangstijd"])) + getTstamp((string)(r["meta"]["eindtijd"])))/2;
      time_t tklen = getTstamp((string)(r["meta"]["eindtijd"])) - getTstamp((string)(r["meta"]["aanvangstijd"]));
      
      std::multimap<time_t, nlohmann::json> candidates;
      for(auto& h : j["hits"]["hits"]) {
	auto d = h["_source"];
	time_t ddmidtstamp = (getTstamp((string)d["startsAt"]) + getTstamp((string)d["endsAt"]))/2;
	time_t ddlen = getTstamp((string)d["endsAt"]) - getTstamp((string)d["startsAt"]);
	double lenrat = (ddlen+1.)/(tklen+1.);
	if((string)d["locationName"]==zaalnaam && lenrat >0.1 && lenrat < 10.0)
	  candidates.insert({{abs(ddmidtstamp - tkmidtstamp)}, d});
	fmt::print("'{}' -> '{}' ({}) {} - {} {} {} {}\n",
		   (string)d["name"], (string)d["slug"], (string)d["locationName"],
		   (string)d["startsAt"], (string)d["endsAt"], lenrat,
		   tklen, ddlen
		   );
	
      }
      if(!candidates.empty()) {
	auto c =candidates.begin()->second;
	fmt::print("Best smart match: {} {}\n", (string)c["name"], (string)c["startsAt"]);
	videourl = "https://debatdirect.tweedekamer.nl/" + (string)c["debateDate"] + "/" + (string)c["categoryIds"][0] +"/"+(string)c["locationId"] +"/"+(string)c["slug"];

      }
      r["videourl"]=videourl;
      string datum = r["meta"]["datum"]; //  = 2026-01-26T09:45:00
      if(datum.empty())
	r["meta"]["datum"] = "Geen datum / ongepland";
      else {
	time_t d = getTstamp(datum);
	r["meta"]["datum"] = humanDutchTimestamp(d);
      }
    }
    catch(exception& e) {
      fmt::print("Error getting debatdirect link: {}\n", e.what());
    }
    res.set_content(r.dump(), "application/json");
  });


  auto doTemplate = [&](const string& name, const string& file, const string& q = string()) {
    sws.d_svr.Get("/"+name+"(/?.*)", [&tp, name, file, q](const httplib::Request &req, httplib::Response &res) {
      inja::Environment e;
      e.set_html_autoescape(true);
      nlohmann::json data;
      if(!q.empty())
	data["data"] = packResultsJson(tp.getLease()->queryT(q));
      
      res.set_content(e.render_file("./partials/"+file, data), "text/html");
    });
  };


  doTemplate("kamerstukdossiers.html", "kamerstukdossiers.html");
  doTemplate("vragen.html", "vragen.html"); // unlisted

  doTemplate("uitleg.html", "uitleg.html"); 

  doTemplate("commissies.html", "commissies.html", "select commissieid,substr(max(datum), 0, 11) mdatum,commissie.afkorting, commissie.naam, inhoudsopgave,commissie.soort from activiteitactor,commissie,activiteit where commissie.id=activiteitactor.commissieid and activiteitactor.activiteitid = activiteit.id group by 1 order by commissie.naam asc");

  doTemplate("kamerleden.html", "kamerleden.html", R"(select fractiezetel.gewicht fzgewicht, persoon.titels, persoon.roepnaam, persoon.tussenvoegsel, persoon.achternaam, persoon.nummer, afkorting from Persoon,fractiezetelpersoon,fractiezetel,fractie where persoon.functie='Tweede Kamerlid' and persoonid=persoon.id and fractiezetel.id=fractiezetelpersoon.fractiezetelid and fractie.id=fractiezetel.fractieid and totEnMet='' union all select fractiezetel.gewicht fzgewicht, '' titels, '' roepnaam, '' tussenvoegsel, 'Vacature' achternaam, nummer, afkorting from FractieZetelVacature,fractieZetel, fractie where totEnMet='' and fractiezetel.id = fractiezetelid and fractie.id = fractieid order by afkorting, fzgewicht)");


  
  doTemplate("geschenken.html", "geschenken.html", "select datum, omschrijving, functie, initialen, tussenvoegsel, roepnaam, achternaam, gewicht,nummer,substr(persoongeschenk.bijgewerkt,0,11)  pgbijgewerkt from persoonGeschenk, Persoon where Persoon.id=persoonId and datum > '2019-01-01' order by persoongeschenk.bijgewerkt desc");

  
  
  sws.d_svr.Get("/index.html", [](const httplib::Request &req, httplib::Response &res) {
    res.status = 301;
    res.set_header("Location", "./");
  });
  
  sws.d_svr.Get("/", [&tp](const httplib::Request &req, httplib::Response &res) {
    auto sqlw = tp.getLease();

    bool onlyRegeringsstukken = req.has_param("onlyRegeringsstukken") && req.get_param_value("onlyRegeringsstukken") != "0";

    string dlim = fmt::format("{:%Y-%m-%d}", fmt::localtime(time(0) - 8*86400));
    nlohmann::json data;
    auto recentDocs = packResultsJson(sqlw->queryT("select Document.datum datum, Document.nummer nummer, Document.onderwerp onderwerp, Document.titel titel, Document.soort soort, Document.bijgewerkt bijgewerkt, ZaakActor.naam naam, ZaakActor.afkorting afkorting from Document left join Link on link.van = document.id left join zaak on zaak.id = link.naar left join  ZaakActor on ZaakActor.zaakId = zaak.id and relatie = 'Voortouwcommissie' where  Document.soort != 'Sprekerslijst' and datum > ? and (? or Document.soort in ('Brief regering', 'Antwoord schriftelijke vragen', 'Voorstel van wet', 'Memorie van toelichting', 'Antwoord schriftelijke vragen (nader)')) and +bronDocument='' order by datum desc, bijgewerkt desc",
						  {dlim, !onlyRegeringsstukken}));


    nlohmann::json out = nlohmann::json::array();
    unordered_set<string> seen;
    for(auto& rd : recentDocs) {
      if(seen.count(rd["nummer"]))
	continue;
      seen.insert(rd["nummer"]);
      
      if(!rd.count("afkorting"))
	rd["afkorting"]="";
      string datum = ((string)rd["datum"]).substr(0,10);

      rd["datum"]=datum;
      string bijgewerkt = ((string)rd["bijgewerkt"]).substr(0,16);
      replaceSubstring(bijgewerkt, "T", "\xc2\xa0"); // &nsbp;
      replaceSubstring(bijgewerkt, "-", "\xe2\x80\x91"); // Non-Breaking Hyphen[1]
      rd["bijgewerkt"] = bijgewerkt;
      if(((string)rd["titel"]).empty())
	rd["titel"] = rd["soort"];
      out.push_back(rd);
    }

    // datum, bijgewerkt, afkorting, onderwerp, titel, nummer

    auto recentVerslagen = packResultsJson(getVerslagen(sqlw.get(), 8));
    for(auto& rv : recentVerslagen) {
      string datum = ((string)rv["datum"]).substr(0,10);

      rv["datum"]=datum;
      time_t updated = getTstampUTC(rv["updated"]);
      
      rv["bijgewerkt"] = fmt::format("{:%Y\xe2\x80\x91%m\xe2\x80\x91%d\xc2\xa0%H:%M}", fmt::localtime(updated));
      //      rd["bijgewerkt"]=
      rv["afkorting"]="Steno";
      // onderwerp should be ok
      rv["onderwerp"]=rv["titel"];
      rv["titel"] = "Verslag (" + (string)rv["status"]+")";
      rv["soort"] = "Verslag";
      rv["nummer"] = ((string)rv["vergaderingId"]).substr(0, 8);
      out.push_back(rv);
    }

    auto recentConsultaties = packResultsJson(getConsultaties(sqlw.get(), 8));
    for(auto& rv : recentConsultaties) {
      string bijgewerkt = rv["bijgewerkt"];
      // 2026-07-19T21:57:31
      // 2026-07-19 21:57
      bijgewerkt.resize(16);
      replaceSubstring(bijgewerkt, "T", "\xc2\xa0"); // &nsbp;
      replaceSubstring(bijgewerkt, "-", "\xe2\x80\x91"); // Non-Breaking Hyphen[1]
      rv["bijgewerkt"]=bijgewerkt;
      
      rv["onderwerp"]=rv["titel"];
      rv["soort"] = "Consultatie";
      rv["titel"] = "Consultatie"; // somehow

      string shortnummer = ((string)rv["id"]).substr(0, 20);
      if(shortnummer.size()==20)
	shortnummer += "\xe2\x80\xa6"; // ellipsis
      rv["shortnummer"] = shortnummer;
      
      if(!rv["departementen"].empty()) {
	nlohmann::json deps = nlohmann::json::parse((string)rv["departementen"]);
	rv["afkorting"] = deps[0];
	rv["naam"] = rv["afkorting"];
      }
      out.push_back(rv);
    }

    for(auto& o : out) {
      string datum = o["datum"];
      replaceSubstring(datum, "-", "\xe2\x80\x91"); // Non-Breaking Hyphen[1]
      o["datum"]=datum;
    }
    
    // beware, 'bijgewerkt' needs to have &nbsp; and non-breaking dashes for all entries
    sort(out.begin(), out.end(), [](auto& a, auto& b) {
      return std::make_tuple((string)a["datum"], (string) a["bijgewerkt"]) >
	std::make_tuple((string)b["datum"], (string) b["bijgewerkt"]);
    });
    data["recentDocs"] = out;

    string f = fmt::format("{:%%-%m-%d}", fmt::localtime(time(0)));
    data["jarigVandaag"] = packResultsJson(sqlw->queryT("select geboortedatum,roepnaam,initialen,tussenvoegsel,achternaam,afkorting,persoon.nummer from Persoon,fractiezetelpersoon,fractiezetel,fractie where geboortedatum like ? and persoon.functie ='Tweede Kamerlid' and  persoonid=persoon.id and fractiezetel.id=fractiezetelpersoon.fractiezetelid and fractie.id=fractiezetel.fractieid and fractiezetelpersoon.totEnMet='' order by achternaam, roepnaam", {f}));

    inja::Environment e;
    e.set_html_autoescape(true);

    res.set_content(e.render_file("./partials/index.html", data), "text/html");
  });

  // experimental, for vragen.html
  sws.d_svr.Get("/recente-kamervragen", [&tp](const httplib::Request &req, httplib::Response &res) {
    res.set_content(packResultsJson(tp.getLease()->queryT("select nummer,onderwerp,naam,gestartOp from Zaak,ZaakActor where zaakid=zaak.id and relatie='Indiener' and gestartOp > '2018-01-01' and soort = 'Schriftelijke vragen' order by gestartOp desc")).dump(), "application/json"); // XXX hardcoded date
  });

  sws.d_svr.Get("/toezeggingen.html", [&tp](const httplib::Request &req, httplib::Response &res) {

    string commissie = req.get_param_value("commissie");
    string fractie = req.get_param_value("fractie");

    auto toez =  packResultsJson(tp.getLease()->queryT("select toezegging.id, tekst, toezegging.nummer, ministerie, status, naamToezegger, substr(activiteit.datum, 0, 11) datum, kamerbriefNakoming, datumNakoming, activiteit.nummer activiteitNummer, persoon.nummer pnummer, initialen, tussenvoegsel, achternaam, functie, fractie.afkorting as fractienaam, voortouwAfkorting, voortouwNaam from Toezegging,Activiteit left join Persoon on persoon.id = toezegging.persoonId left join Fractie on fractie.id = toezegging.fractieId where  Toezegging.activiteitId = activiteit.id and status != 'Voldaan' order by activiteit.datum desc"));
    
    map<string, unsigned int> mincount, voortouwcount, fractiecount;
    unordered_map<string, string> abbr2title;
    for(const auto& t : toez) {
      if(t.count("ministerie"))
	mincount[t["ministerie"]]++;
      if(t.count("voortouwAfkorting")) {
	voortouwcount[t["voortouwAfkorting"]]++;
	abbr2title[t["voortouwAfkorting"]] = t["voortouwNaam"];
      }
      if(t.count("fractienaam"))
	fractiecount[t["fractienaam"]]++;
    }

    nlohmann::json jmincount, jvoortouwcount, jfractiecount;
    for(const auto& c : {&mincount, &voortouwcount, &fractiecount}) {
      for(const auto& [item, count]: *c) {
	if(item.empty())
	  continue;
	if(c == &mincount)
	  jmincount.push_back(nlohmann::json({{"item", item}, {"escitem", urlEscape(item)}, {"count", count}}));
	else if(c == &voortouwcount)
	  jvoortouwcount.push_back(nlohmann::json({{"item", item},
						   {"fullitem", abbr2title[item]},
						   {"escitem", urlEscape(item)}, {"count", count}}));
	else if(c == &fractiecount)
	  jfractiecount.push_back(nlohmann::json({{"item", item},  {"escitem", urlEscape(item)}, {"count", count}}));
      }
    }

    nlohmann::json filtered = nlohmann::json::array();
    if(!commissie.empty()) {
      for(auto& t : toez) {
	if(t["voortouwAfkorting"]==commissie)
	  filtered.push_back(t);
      }
    }
    else if(!fractie.empty()) {
      for(auto& t : toez) {
	//	cout<<t["fractienaam"] <<"  == " << fractie << endl;
	if(t["fractienaam"] == fractie)
	  filtered.push_back(t);
      }
    }
    else {
      int limit = 1000;
      filtered.clear();
      for(const auto& t : toez) {
	if(!(limit--))
	  break;
		
	filtered.push_back(t);
      }
    }
    
    inja::Environment e;
    e.set_html_autoescape(true);
    nlohmann::json data;
    data["data"] = filtered;
    data["voortouw"] = commissie;
    data["fractie"] = fractie;
    data["mincount"] = jmincount;
    data["fractiecount"] = jfractiecount;
    data["voortouwcount"] = jvoortouwcount;
    
    res.set_content(e.render_file("./partials/toezeggingen.html", data), "text/html");
  });
  
  sws.d_svr.Get("/open-vragen.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string fractie=req.get_param_value("fractie");
    string ministerie=req.get_param_value("ministerie");
    
    nlohmann::json data;
    auto lease = tp.getLease();

    auto ovragen =  packResultsJson(lease->queryT("select openvragen.*, zaak.gestartOp, aantal, json_group_array(naam) as namen, max(naam) filter (where relatie='Indiener') as indiener, json_group_array(relatie) as relaties, json_group_array(zaakactor.functie) as functies, max(persoon.nummer) filter (where relatie='Indiener') as indiennummer from openvragen,zaakactor,zaak left join persoon on persoon.id=persoonid left join SchriftelijkeVraagStat on SchriftelijkeVraagStat.documentNummer = openvragen.docunummer where zaakactor.zaakid = openvragen.id and zaak.nummer=openvragen.nummer group by openvragen.id order by gestartOp desc"));

    map<string, unsigned int> fcounts;
    map<string, unsigned int> minicounts;
    int totlaatzonderuitstel=0;
    for(auto& ov : ovragen) {
      /*
        namen = ["E. Heinen","T. van Oostenbruggen","P.H. Omtzigt","J.N. van Vroonhoven"]
     relaties = ["Gericht aan","Gericht aan","Indiener","Medeindiener"]
     functies = ["minister van Financiën","staatssecretaris van Financiën","Tweede Kamerlid","Tweede Kamerlid"]
 indiennummer = 2401
      */
      ov["gestartOp"] = ((string)ov["gestartOp"]).substr(0,10);      

      nlohmann::json functies = nlohmann::json::parse((string)ov["functies"]);
      set<string> dest;
      for(auto& f : functies) {
	string aan = f;
	// this also catches minister-president
	if(aan.find("inister") == string::npos && aan.find("taatssecretaris")==string::npos) {
	  continue;
	}
	replaceSubstring(aan, "minister van ", "");
	replaceSubstring(aan, "minister voor " , "");
	replaceSubstring(aan, "staatssecretaris van ", "");
	if(aan=="minister-president")
	  aan="Algemene Zaken";
	if(dest.insert(aan).second)
	  minicounts[aan]++;
      }
      string aan;
      for(const auto& d : dest) {
	if(!aan.empty())
	  aan+=" | ";
	aan += d;
      }
	
      ov["aan"] = aan;
      if(ov.count("indiennummer") && ov["indiennummer"].is_number()) {
	string f = getPartyFromNumber(lease.get(), ov["indiennummer"], false);
	ov["fractie"] = f;
	fcounts[f]++;
      }
      else
	ov["fractie"]="?";
    }
    
    if(!fractie.empty()) {
      data["fractie"] = fractie;
      data["ministerie"]="";
      nlohmann::json filtered = nlohmann::json::array();
      for(const auto & ov : ovragen) {
	if(ov["fractie"] == fractie) {
	  filtered.push_back(ov);
	}
      }
      data["openVragen"] = filtered;
    }
    else if(!ministerie.empty()) {
      data["fractie"]="";
      data["ministerie"]=ministerie;

      nlohmann::json filtered = nlohmann::json::array();
      for(const auto & ov : ovragen) {
	string aan = ov["aan"];
	if(aan.find(ministerie) != string::npos) {
	  filtered.push_back(ov);
	}
      }
      data["openVragen"] = filtered;
    }
    else {
      data["openVragen"] = ovragen;
      data["fractie"]="";
      data["ministerie"]="";
    }

    int totaalvragen=0;
    for(auto& ov : data["openVragen"]) {
      if(ov["aantal"].is_number()) {
	totaalvragen += (int)ov["aantal"];
      }

      time_t van = getTstampUTC(ov["gestartOp"]);
      if(van < time(0) - 3*7*86400 && ov["numuitstel"] == 0) {
	ov["laatzonderuitstel"]=1;
	totlaatzonderuitstel++;
      }
      else {
	ov["laatzonderuitstel"]=0;
      }
    }
    data["aantalvragen"] = totaalvragen;    
    nlohmann::json fractiecounts;
    for(const auto& [fractie, count] : fcounts) {
      fractiecounts.push_back(nlohmann::json::object({{"fractie", fractie},
						      {"count", count}}));
    }
    nlohmann::json ministeriecounts;
    std::unordered_map<string,string> afkos
      {
	{"Algemene Zaken", "AZ"},
	{"Defensie", "DEF"},
	{"Binnenlandse Zaken en Koninkrijksrelaties", "BZK"},
	{"Economische Zaken", "EZ"},
	{"Volksgezondheid, Welzijn en Sport", "VWS"},
	{"Sociale Zaken en Werkgelegenheid", "SZW"},
	{"Volkshuisvesting en Ruimtelijke Ordening", "VRO"},
	{"Klimaat en Groene Groei", "KGG"},
	{"Onderwijs, Cultuur en Wetenschap", "OCW"},
	{"Asiel en Migratie", "A&M"},
	{"Justitie en Veiligheid", "J&V"},
	{"Landbouw, Visserij, Voedselzekerheid en Natuur", "LVVN"},
	{"Infrastructuur en Waterstaat", "I&W"},
	{"Financiën", "FIN"},
	{"Buitenlandse Handel en Ontwikkelingshulp", "BHO"},
	{"Buitenlandse Zaken", "BZ"},
      };
    for(const auto& [mini, count] : minicounts) {
      string afko = mini;
      if(auto iter = afkos.find(mini); iter != afkos.end())
	afko = iter->second;
      ministeriecounts.push_back(nlohmann::json::object({{"ministerie", mini},
							 {"afko", afko},
							 {"count", count}}));
    }

    data["fractiecounts"]=fractiecounts;
    data["ministeriecounts"]=ministeriecounts;
    data["totlaatzonderuitstel"] = totlaatzonderuitstel;
    inja::Environment e;
    e.set_html_autoescape(true);

    res.set_content(e.render_file("./partials/open-vragen.html", data), "text/html");
  });

    sws.d_svr.Get("/getdoc/:nummer", [&tp](const httplib::Request &req, httplib::Response &res) {
    auto sqlw = tp.getLease();
    string nummer=req.path_params.at("nummer"); // 2023D41173

    string id, contentType;
    if(nummer.length()==36 && nummer.find_first_not_of("0123456789abcdef-") == string::npos) {
      id = nummer;
      auto ret = sqlw->queryT("select contentType from Document where id=?", {id});
      if(!ret.empty()) {
	contentType = get<string>(ret[0]["contentType"]);
      }
      else {
	ret = sqlw->queryT("select contentType from Verslag where id=?", {id});
	if(ret.empty()) {
	  fmt::print("Kon {} niet vinden, niet als document, niet als verslag\n", id);
	  res.set_content("Found nothing!!", "text/plain");
	  res.status=404;
	  return;
	}
	contentType = get<string>(ret[0]["contentType"]);
      }
    }
    else {
      auto ret=sqlw->queryT("select * from Document where nummer=? order by rowid desc limit 1", {nummer});
      if(ret.empty()) {
	res.set_content("Found nothing!!", "text/plain");
	res.status=404;
	return;
      }
      id = get<string>(ret[0]["id"]);
      contentType = get<string>(ret[0]["contentType"]);

    }
    sqlw.release();
    string content = getHtmlForDocument(id);
    res.set_content(content, "text/html; charset=utf-8");
  });


  sws.d_svr.Get("/besluiten.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    nlohmann::json data;
    string dlim = fmt::format("{:%Y-%m-%d}", fmt::localtime(time(0) - 8*86400));
    auto besluiten =  packResultsJson(tp.getLease()->queryT("select activiteit.datum, activiteit.nummer anummer, zaak.nummer znummer, agendapuntZaakBesluitVolgorde volg, besluit.status,agendapunt.onderwerp aonderwerp, zaak.onderwerp zonderwerp, naam indiener, besluit.tekst from besluit,agendapunt,activiteit,zaak left join zaakactor on zaakactor.zaakid = zaak.id and relatie='Indiener' where besluit.agendapuntid = agendapunt.id and activiteit.id = agendapunt.activiteitid and zaak.id = besluit.zaakid and datum > ? order by datum asc,agendapuntZaakBesluitVolgorde asc", {dlim}));

    for(auto& b : besluiten) {
      b["datum"] = ((string)b["datum"]).substr(0,10);
    }
    data["besluiten"] = besluiten;

    inja::Environment e;
    e.set_html_autoescape(true);

    res.set_content(e.render_file("./partials/besluiten.html", data), "text/html");
  });
  
  // this is still alpine.js based though somehow!
  sws.d_svr.Get("/activiteit.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.get_param_value("nummer");
    nlohmann::json data;
    auto act = packResultsJson(tp.getLease()->queryT("select * from Activiteit where nummer=?", {nummer}));

    if(act.empty()) {
      res.status=404;
      res.set_content("Activiteit niet gevonden - soms verwijdert de Tweede Kamer documenten, vergaderingen, verslagen etc. Probeer het later nog eens!", "text/plain");
      return;
    }
    inja::Environment e;
    e.set_html_autoescape(true);

    data = act[0];
    
    res.set_content(e.render_file("./partials/activiteit.html", data), "text/html");
  });

  sws.d_svr.Get("/activiteit.ics", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer = req.get_param_value("nummer");
    auto db = tp.getLease();
    const auto acts = db->query("select a.aanvangstijd aanvangstijd, a.bijgewerkt bijgewerkt, a.eindtijd eindtijd, a.nummer nummer, a.noot noot, a.onderwerp onderwerp, a.soort soort, a.voortouwNaam voortouwNaam, z.naam as zaalnaam from Activiteit a left join Reservering r on r.activiteitId=a.id left join Zaal z on z.id=r.zaalId where a.nummer=?", {nummer});

    if(acts.empty()) {
      res.status=404;
      res.set_content("Activiteit niet gevonden", "text/plain");
      return;
    }

    const auto &act = acts[0];

    // Thunderbird uses the file basename as the name of the imported calendar, so pick something recognizable
    string fn = fmt::format("{} {}.ics", act.at("nummer"), act.at("onderwerp"));
    replaceSubstring(fn, "\"", "");

    res.set_header("Content-Disposition", "attachment; filename=\"" + fn + "\"");
    res.set_content(ical(act), "text/calendar");
  });

  sws.d_svr.Get("/activiteiten.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    // from 4 days ago into the future
    string dlim = getDateDBFormat(time(0)-4*86400);

    string today = getTodayDBFormat();
    
    auto acts = packResultsJson(tp.getLease()->queryT("select Activiteit.datum datum, activiteit.bijgewerkt bijgewerkt, activiteit.nummer nummer, naam, noot, onderwerp, besloten, voortouwAfkorting, voortouwNaam from Activiteit left join Reservering on reservering.activiteitId=activiteit.id  left join Zaal on zaal.id=reservering.zaalId where datum > ? order by datum asc", {dlim}));

    bool noMarkerYet = true;
    struct Commie
    {
      string afko;
      string naam;
      bool operator<(const Commie& b) const
      {
	return std::tie(afko, naam) < std::tie(b.afko, b.naam);
      }
      
    };

    // if set, this means the page will filter on this
    string commissie = req.get_param_value("commissie");
    
    set<Commie> commies;
    for(auto& a : acts) {
      a["naam"] = htmlEscape(a["naam"]);
      a["onderwerp"] = htmlEscape(a["onderwerp"]);
      string datum = a["datum"];
      commies.insert({a["voortouwAfkorting"], a["voortouwNaam"]});
      datum=datum.substr(0,16);
      replaceSubstring(datum, "T", "&nbsp;");
      a["datum"]=datum;

      if(noMarkerYet == true && datum >= today && (commissie.empty() || commissie == (string)a["voortouwAfkorting"])) {
	a["marker"]="vandaag";
	noMarkerYet = false;
      }
      else
	a["marker"] = "";
    }
    nlohmann::json data = nlohmann::json::object();
    data["data"] = acts;
    data["meta"]["commissie"] = commissie; 
    data["meta"]["commies"] = nlohmann::json::array();
    for(const auto& c : commies) {
      nlohmann::json commie = nlohmann::json::object();
      commie["afko"] = c.afko;
      commie["escafko"] = urlEscape(c.afko);
      commie["naam"] = c.naam;
      data["meta"]["commies"].push_back(commie);
      if(c.afko == (string)data["meta"]["commissie"])
	data["meta"]["commissienaam"] = c.naam;
    }

    
    inja::Environment e;
    e.set_html_autoescape(false); // NOTE WELL!

    res.set_content(e.render_file("./partials/activiteiten.html", data), "text/html");
  });

  sws.d_svr.Get("/ongeplande-activiteiten.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    auto acts = packResultsJson(tp.getLease()->queryT("select Activiteit.datum datum, activiteit.bijgewerkt bijgewerkt, activiteit.nummer nummer, naam, noot, onderwerp, besloten, voortouwAfkorting, voortouwNaam from Activiteit left join Reservering on reservering.activiteitId=activiteit.id  left join Zaal on zaal.id=reservering.zaalId where datum='' order by bijgewerkt desc"));

    struct Commie
    {
      string afko;
      string naam;
      bool operator<(const Commie& b) const
      {
	return std::tie(afko, naam) < std::tie(b.afko, b.naam);
      }
      
    };
    set<Commie> commies;
    for(auto& a : acts) {
      a["naam"] = htmlEscape(a["naam"]);
      a["onderwerp"] = htmlEscape(a["onderwerp"]);
      a["bijgewerkt"] = ((string)a["bijgewerkt"]).substr(0, 10);
      commies.insert({a["voortouwAfkorting"], a["voortouwNaam"]});
    }
    nlohmann::json data = nlohmann::json::object();
    data["data"] = acts;
    data["meta"]["commissie"] = req.get_param_value("commissie");
    data["meta"]["commies"] = nlohmann::json::array();
    for(const auto& c : commies) {
      nlohmann::json commie = nlohmann::json::object();
      commie["afko"] = c.afko;
      commie["escafko"] = urlEscape(c.afko);
      commie["naam"] = c.naam;
      data["meta"]["commies"].push_back(commie);
      if(c.afko == (string)data["meta"]["commissie"])
	data["meta"]["commissienaam"] = c.naam;
    }

    inja::Environment e;
    e.set_html_autoescape(false); // NOTE WELL!

    res.set_content(e.render_file("./partials/ongeplande-activiteiten.html", data), "text/html");
  });

  sws.d_svr.Get("/commissie.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id =req.get_param_value("id");

    auto deets = tp.getLease()->queryT("select * from commissie where id=?", {id});
    if(deets.empty()) {
      res.status = 404;
      res.set_content("Geen commissie met id "+id, "text/plain");
      return;
    }
    
    inja::Environment e;
    e.set_html_autoescape(true);
    nlohmann::json data;

    data["id"] = id;
    data["naam"] = eget(deets[0], "naam");

    res.set_content(e.render_file("./partials/commissie.html", data), "text/html");
  });
  
  sws.d_svr.Get("/ksd.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    int nummer=atoi(req.get_param_value("ksd").c_str()); // 36228
    string toevoeging=req.get_param_value("toevoeging").c_str();
    auto sqlw = tp.getLease();
    auto docs = packResultsJson(sqlw->queryT("select document.nummer docnummer,* from Document,Kamerstukdossier where kamerstukdossier.nummer=? and kamerstukdossier.toevoeging=? and Document.kamerstukdossierid = kamerstukdossier.id order by volgnummer desc", {nummer, toevoeging}));
    nlohmann::json data = nlohmann::json::object();
    for(auto& d : docs) {
      d["datum"] = ((string)d["datum"]).substr(0, 10);
    }
    data["docs"] = docs;

    auto meta = sqlw->queryT("select * from kamerstukdossier where nummer=? and toevoeging=?",
			     {nummer, toevoeging});
    
    if(!meta.empty())
      data["meta"] = packResultsJson(meta)[0];
    else {
      res.set_content(fmt::format("Kan kamerstukdossier {} {} niet vinden", nummer, toevoeging), "text/plain");
      res.status = 404;
      return;
    }
      
    inja::Environment e;
    e.set_html_autoescape(true);

    res.set_content(e.render_file("./partials/ksd.html", data), "text/html");
  });
  
  sws.d_svr.Get("/get/:nummer", [](const httplib::Request &req, httplib::Response &res) {
    string nummer=req.path_params.at("nummer"); // 2023D41173
    res.status = 301;
    res.set_header("Location", "../document.html?nummer="+nummer);
    res.set_content("Redirecting..", "text/plain");
  });

  sws.d_svr.Get("/document.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string nummer = req.get_param_value("nummer"); // 2023D41173
    auto sqlw = tp.getLease();

    if(nummer.length() > 13 &&
       ranges::all_of(nummer.cbegin(), nummer.cend(),
		      [](char c) { return isalnum(c) || c=='-'; })) {
      res.status = 301;
      res.set_header("Location", "verslag.html?vergaderingid="+nummer);
      return;
    }

    nlohmann::json data = nlohmann::json::object();
    auto ret=sqlw->queryT("select Document.*, DocumentVersie.externeidentifier, DocumentVersie.versienummer, DocumentVersie.extensie from Document left join DocumentVersie on DocumentVersie.documentId = Document.id where nummer=? limit 1", {nummer});
    if(ret.empty()) {
      res.set_content("Found nothing in document.html!!", "text/plain");
      res.status = 404;
      return;
    }

    
    if(eget(ret[0], "soort") == "Schriftelijke vragen") {
      auto antwoorden = sqlw->queryT("select document2.nummer,document2.onderwerp from Document,link, zaak, link as link2, document document2 where document.nummer=? and link.van=document.id and link.linkSoort='Zaak' and zaak.id=link.naar and link2.naar=zaak.id and document2.id = link2.van and document2.soort='Antwoord schriftelijke vragen'", {nummer});
      data["antwoorden"] = packResultsJson(antwoorden);
    }
    else
      data["antwoorden"] = nlohmann::json::array();
    
    string externeid = eget(ret[0], "externeidentifier");
    data["meta"] = packResultsJson(ret)[0];
    data["meta"]["datum"] = ((string)data["meta"]["datum"]).substr(0, 10);

    data["meta"]["isImproved"]= isDocumentIdImproved(eget(ret[0], "id"));
    string bijgewerkt = data["meta"]["bijgewerkt"];
    if(bijgewerkt.size() > 10) {
      bijgewerkt[10]=' ';
      bijgewerkt.resize(16);
    }
    data["meta"]["bijgewerkt"] = bijgewerkt;    
    string kamerstukdossierId, kamerstuktoevoeging;
    int kamerstuknummer=0, kamerstukvolgnummer=0;
    string kamerstuktitel;
    try {
      kamerstukdossierId = get<string>(ret[0]["kamerstukdossierId"]);
      auto kamerstuk = sqlw->queryT("select * from kamerstukdossier where id=? order by rowid desc limit 1", {kamerstukdossierId});
      if(!kamerstuk.empty()) {
	kamerstuknummer = get<int64_t>(kamerstuk[0]["nummer"]);
	kamerstuktoevoeging = get<string>(kamerstuk[0]["toevoeging"]);
	kamerstuktitel = get<string>(kamerstuk[0]["titel"]);
	kamerstukvolgnummer = get<int64_t>(ret[0]["volgnummer"]);

	data["kamerstuk"]["nummer"]=kamerstuknummer;
	data["kamerstuk"]["toevoeging"]=kamerstuktoevoeging;
	data["kamerstuk"]["titel"]=kamerstuktitel;
	data["kamerstuk"]["volgnummer"]=kamerstukvolgnummer;
      }
    }
    catch(exception& e) {
      fmt::print("Could not get kamerstukdetails: {}\n", e.what());
    }

    string bronDocumentId = std::get<string>(ret[0]["bronDocument"]);
    
    string dir="kamervragen";
    if(data["meta"]["soort"]=="Brief regering")
      dir = "brieven_regering";
    
    data["kamerurl"] = fmt::format("https://www.tweedekamer.nl/kamerstukken/{}/detail?id={}&did={}", 	     dir,
			     get<string>(ret[0]["nummer"]),
			     get<string>(ret[0]["nummer"]));

    string documentId=get<string>(ret[0]["id"]);
    auto versions = getVersionsForId(documentId);
    fmt::print("Versions of {}: {}\n", documentId, versions);
    int c = 1;
    data["versions"] = nlohmann::json::object();
    for(const auto& v : versions) {
      data["versions"][to_string(c)] = v;
      c++;
    }
    data["docactors"]= packResultsJson(sqlw->queryT("select DocumentActor.*, Persoon.nummer from DocumentActor left join Persoon on Persoon.id=Documentactor.persoonId where documentId=? order by relatie", {documentId}));

    for(auto& da : data["docactors"]) {
      if(da["nummer"] != "")
	da["fractie"] = getPartyFromNumber(sqlw.get(), (int)da["nummer"]);
    }

    if(!bronDocumentId.empty()) {
      data["brondocumentData"] = packResultsJson(sqlw->queryT("select * from document where id=? order by rowid desc limit 1", {bronDocumentId}));
    }

    data["bijlagen"] = packResultsJson(sqlw->queryT("select * from document where bronDocument=?", {documentId}));
    
    auto zlinks = sqlw->queryT("select distinct(naar) as naar, zaak.nummer znummer from Link,Zaak where van=? and naar=zaak.id and category='Document' and linkSoort='Zaak'", {documentId});

    set<string> zids;
    for(auto& zlink : zlinks) {
      zids.insert(eget(zlink, "naar"));
    }

    if(zids.size() == 1 && data["antwoorden"].empty() && data["meta"]["soort"]=="Schriftelijke vragen") {
      cout<<"Onbeantwoordde vraag, zaaknummer: "<< eget(zlinks[0], "znummer") << endl;
      data["meta"]["zaaknummer"] = eget(zlinks[0], "znummer");
    }
    else {
      data["meta"]["zaaknummer"]="";
    }
    
    if(zids.empty()) {
      try {
	auto harvestzaken = getZakenFromDocument(documentId);
	for(auto& [nummer, zid] : harvestzaken) {
	  if(!zids.count(zid)) {
	    cout<<"Stuffing in zaak "<<nummer<<endl;
	    zlinks.push_back(std::unordered_map<std::string,MiniSQLite::outvar_t>{{"naar", zid}, {"znummer", nummer}});
	  }
	}
      }
      catch(std::exception& e) {
	cout<<"Search engine did not cooperate getting us the text of the document: "<<e.what()<<endl;
      }
    }
    
    set<string> actids;
    set<string> znummers;
    for(auto& zlink : zlinks) {
      string zaakId = get<string>(zlink["naar"]);
      string znummer = get<string>(zlink["znummer"]);
      auto zactors = packResultsJson(sqlw->queryT("select * from Zaak,ZaakActor where zaak.id=?  and ZaakActor.zaakId = zaak.id and relatie not like '%indiener%' order by relatie", {zaakId}));
      data["zaken"][znummer]["actors"] = zactors;

      if(!zactors.empty()) {
	for(auto& z: zactors) {
	  znummers.insert((string)(z["nummer"]));
	  if(data["meta"]["soort"]=="Motie")
	    data["kabinetsappreciatie"] = z["kabinetsappreciatie"];
	}
      }

      data["zaken"][znummer]["docs"] = packResultsJson(sqlw->queryT("select * from Document,Link where Link.naar=? and link.van=Document.id", {zaakId}));

      data["zaken"][znummer]["stemmingen"] = getBesluitenFromZaak(sqlw, znummer);
      data["zaken"][znummer]["besluiten"] = packResultsJson(sqlw->queryT("select * from besluit where zaakid=? order by rowid", {zaakId}));
      set<string> agendapuntids;
      for(auto& b: data["zaken"][znummer]["besluiten"]) {
	agendapuntids.insert((string)b["agendapuntId"]);
      }

      for(auto& agendapuntid : agendapuntids) {
	auto agendapunten = sqlw->queryT("select * from Agendapunt where id = ?", {agendapuntid});
	for(auto& agendapunt: agendapunten)
	  actids.insert(get<string>(agendapunt["activiteitId"]));
      }
    }
    data["znummers"]=znummers;
    nlohmann::json activiteiten = nlohmann::json::array();

    if(!actids.empty()) {
      for(auto& actid : actids) {
	auto activiteit = packResultsJson(sqlw->queryT("select * from Activiteit where id = ? order by rowid desc limit 1", {actid}));
	for(auto&a : activiteit) {
	  string dtmp = a["datum"];
	  if(dtmp.size() < 16)
	    a["datum"]="Geen datum";
	  else {
	    dtmp.resize(16);
	    dtmp[10]= ' ';
	    a["datum"] = dtmp;
	  }
	  activiteiten.push_back(a);
	}
      }
    }
    // directly linked activity
    auto diract = packResultsJson(sqlw->queryT("select Activiteit.* from Link,Activiteit where van=? and naar=Activiteit.id", {documentId}));
    for(auto&a : diract) {
      string dtmp = a["datum"];
      if(dtmp.size() < 16)
	a["datum"]="Geen datum";
      else {
	dtmp.resize(16);
	dtmp[10]= ' ';
	a["datum"] = dtmp;
      }
      activiteiten.push_back(a);
    }
    sort(activiteiten.begin(), activiteiten.end(), [](auto&a, auto&b) {
      return a["datum"] < b["datum"];
    });
    data["activiteiten"] = activiteiten;

    inja::Environment e;
    e.set_html_autoescape(false);

    bulkEscape(data); 

    if(!externeid.empty() && haveExternalIdFile(externeid)) {
      string content = getBareHtmlFromExternal(externeid);
      content = enrichHTML(content, sqlw.get());
      data["content"] = content;
    }
    else if(get<string>(ret[0]["contentType"])=="application/pdf") {
      string agent;
      if (req.has_header("User-Agent")) {
	agent = req.get_header_value("User-Agent");
      }
      if(agent.find("Firefox") == string::npos && (agent.find("iPhone") != string::npos || agent.find("Android") != string::npos ))
	data["meta"]["iframe"]="getdoc";
      else
	data["meta"]["iframe"]="getraw";
    }
    else {
      string content = getHtmlForDocument(documentId, true); // bare!
      content = enrichHTML(content, sqlw.get());
      data["content"] = content;
      
      data["meta"]["iframe"] = "getdoc";
    }
    res.set_content(e.render_file("./partials/getorig.html", data), "text/html");
  });

  sws.d_svr.Get("/ksds", [&tp](const httplib::Request &req, httplib::Response &res) {
    string q = req.get_param_value("q"); // 9e79de98-e914-4dc8-8dc7-6d7cb09b93d7

    auto ksds = tp.getLease()->queryT("select nummer,titel,toevoeging from Kamerstukdossier where (titel like '%' || ? || '%') or (nummer=?) order by nummer desc, toevoeging desc limit 100", {q, q});
    cout<<"Got "<<ksds.size()<<" hits"<<endl;
    nlohmann::json ret = nlohmann::json::array();
    for(const auto& k : ksds)
      ret.push_back(fmt::format("{}{}{} {}",
				iget(k, "nummer"),
				eget(k, "toevoeging").empty() ? "" : "-",
				eget(k, "toevoeging"),
				eget(k, "titel")));
    res.set_content(ret.dump(), "application/json");
  });


  sws.d_svr.Get("/oo-verantwoordelijken", [&tp](const httplib::Request &req, httplib::Response &res) {
    string q = req.get_param_value("q");

    auto vera = tp.getLease()->queryT("select distinct(verantwoordelijke) v from oodocument where v like '%' || ? || '%'", {q});
    cout<<"Got "<<vera.size()<<" hits"<<endl;
    nlohmann::json ret = nlohmann::json::array();
    for(const auto& k : vera)
      ret.push_back(eget(k, "v"));
    res.set_content(ret.dump(), "application/json");
  });

  
  sws.d_svr.Get("/verslag.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id = req.get_param_value("vergaderingid"); // 9e79de98-e914-4dc8-8dc7-6d7cb09b93d7
    auto verslagen = packResultsJson(tp.getLease()->queryT("select *,substr(datum,0,11) datum from vergadering,verslag where verslag.vergaderingid=vergadering.id and status != 'Casco' and vergadering.id=? order by datum desc, verslag.updated desc limit 1", {id}));
    if(verslagen.empty()) {
      res.status = 404;
      res.set_content("Geen vergadering gevonden", "text/plain");
      return;
    }

    nlohmann::json data = verslagen[0];
    
    // 2024-09-19T12:19:10.3141655Z
    string updated = data["updated"];
    struct tm tm={};
    strptime(updated.c_str(), "%Y-%m-%dT%H:%M:%S", &tm);
    time_t then = timegm(&tm);
    data["updated"] = fmt::format("{:%Y-%m-%d %H:%M}", fmt::localtime(then));
    // this accidentally gets the "right" id 

    inja::Environment e;
    e.set_html_autoescape(false); // XX 

    bulkEscape(data); 
    data["htmlverslag"]=enrichHTML(getHtmlForDocument(data["id"], true), tp.getLease().get());
    res.set_content(e.render_file("./partials/verslag.html", data), "text/html");
  });


  sws.d_svr.Get("/oo.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    string id = req.get_param_value("nummer"); // 9e79de98-e914-4dc8-8dc7-6d7cb09b93d7

    auto lease = tp.getLease();
    auto oodocs = packResultsJson(lease->queryT("select * from OODocument where id=?", {id}));
    if(oodocs.empty()) {
      res.status = 404;
      res.set_content("Geen documenten gevonden", "text/plain");
      return;
    }

    
    nlohmann::json data = oodocs[0];

    string omschrijvingen = data["omschrijvingen"];
    nlohmann::json arr = nlohmann::json::parse(omschrijvingen); // this is a json array
    data["omschrijvingen"]=arr;

    data["bronTitel"]="";
    if((string)data["bronDocument"]!="") {
      auto bron=lease->queryT("select titel from OODocument where id=?", {(string)data["bronDocument"]});
      if(!bron.empty())
	data["bronTitel"] = eget(bron[0], "titel");
    }
    
    auto reldocs = packResultsJson(lease->queryT("select * from OODocument where brondocument=?", {id}));
    cout<<"Had "<<reldocs.size()<<" related/child OOdocuments"<<endl;
    data["reldocs"] = reldocs;
    // 2024-09-19T12:19:10.3141655Z
    string updated = data["mutatiedatumtijd"];
    struct tm tm={};
    strptime(updated.c_str(), "%Y-%m-%dT%H:%M:%S", &tm);
    time_t then = timegm(&tm);
    data["mutatiedatumtijd"] = fmt::format("{:%Y-%m-%d %H:%M}", fmt::localtime(then));

    inja::Environment e;
    e.set_html_autoescape(false); // XX 

    bulkEscape(data); 
    //    data["htmlverslag"]="";
    res.set_content(e.render_file("./partials/oo.html", data), "text/html");
  });

  
  sws.d_svr.Get("/verslagen.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    auto tmp = getVerslagen(tp.getLease().get(), 2*365);
    inja::Environment e;
    e.set_html_autoescape(true);
    nlohmann::json data;
    data["recenteVerslagen"] = packResultsJson(tmp);
    
    res.set_content(e.render_file("./partials/verslagen.html", data), "text/html");
  });

  
  sws.d_svr.Get("/recent-kamerstukdossiers", [&tp](const httplib::Request &req, httplib::Response &res) {
    
    auto docs = tp.getLease()->queryT("select kamerstukdossier.nummer, max(document.datum) mdatum,kamerstukdossier.titel,kamerstukdossier.toevoeging,hoogsteVolgnummer from kamerstukdossier,document where document.kamerstukdossierid=kamerstukdossier.id  group by kamerstukdossier.id,toevoeging order by 2 desc limit 250");
    // XXX hardcoded date
    res.set_content(packResultsJsonStr(docs), "application/json");
    fmt::print("Returned {} kamerstukdossiers\n", docs.size());
  });


  sws.d_svr.Get("/ontoegankelijk.html", [&tp](const httplib::Request &req, httplib::Response &res) {
    nlohmann::json data;
    auto imp = getImprovedDocuments();
    nlohmann::json ontoegankelijk = nlohmann::json::array();
    int count=0;
    for(const auto& o : imp) {
      if(count++ >= 200)
	break;
      nlohmann::json oj = nlohmann::json::object();
      oj["id"] = o.id;
      oj["datum"] = o.datum;
      oj["nummer"] = o.nummer;
      oj["onderwerp"] = o.onderwerp;
      ontoegankelijk.push_back(oj);
    }

    data["ontoegankelijk"] = ontoegankelijk;
    inja::Environment e;
    e.set_html_autoescape(true); 

    res.set_content(e.render_file("./partials/ontoegankelijk.html", data), "text/html");
    
  });
  
  // select * from persoonGeschenk, Persoon where Persoon.id=persoonId order by Datum desc


  /* stemmingen. Poeh. Een stemming is eigenlijk een Stem, en ze zijn allemaal gekoppeld aan een besluit.
     een besluit heeft een Zaak en een Agendapunt
     een agendapunt hoort weer bij een activiteit, en daar vinden we eindelijk een datum

     Er zijn vaak twee besluiten per motie, eentje "ingediend" en dan nog een besluit waarop
     gestemd wordt.
     
  */

  sws.d_svr.Get("/stemmingen.html", [&tp](const httplib::Request &req, httplib::Response &res) {

    auto sqlw = tp.getLease();
    nlohmann::json besluiten;
    nlohmann::json stemmingen = nlohmann::json::array();
    int weeks = 3;
    for( ; weeks < 19; weeks *= 2)  {
      string start = fmt::format("{:%Y-%m-%d}", fmt::localtime(time(0) - weeks * 7 * 86400));
      besluiten = packResultsJson(sqlw->queryT("select besluit.id as besluitid, besluit.soort as besluitsoort, besluit.tekst as besluittekst, besluit.opmerking as besluitopmerking, activiteit.datum, activiteit.nummer anummer, zaak.nummer znummer, agendapuntZaakBesluitVolgorde volg, besluit.status,agendapunt.onderwerp aonderwerp, zaak.onderwerp zonderwerp, naam indiener from besluit,agendapunt,activiteit,zaak left join zaakactor on zaakactor.zaakid = zaak.id and relatie='Indiener' where besluit.agendapuntid = agendapunt.id and activiteit.id = agendapunt.activiteitid and zaak.id = besluit.zaakid and datum > ? order by datum desc,agendapuntZaakBesluitVolgorde asc", {start}));
    
      for(auto& b : besluiten) {
	VoteResult vr;
	if(!getVoteDetail(sqlw.get(), b["besluitid"], vr))
	  continue;
	
	/*
	  fmt::print("{}, voor: {} ({}), tegen: {} ({}), niet deelgenomen: {} ({})\n",
	  (string)b["besluitid"],
	  vr.voorpartij, vr.voorstemmen,
	  vr.tegenpartij, vr.tegenstemmen,
	  vr.nietdeelgenomenpartij, vr.nietdeelgenomen);
	*/
	string datum = b["datum"]; // 2024-10-10T12:13:14
	if(datum.size() > 10) {
	  datum.resize(16);
	  datum[10]=' ';
	}

	b["datum"] = datum;
	b["voorpartij"] = vr.voorpartij;
	b["tegenpartij"] = vr.tegenpartij;
	b["voorstemmen"] = vr.voorstemmen;
	b["tegenstemmen"] = vr.tegenstemmen;
	b["nietdeelgenomenstemmen"] = vr.nietdeelgenomen;
	stemmingen.push_back(b);
      }
      if(stemmingen.size() < 30) {
	stemmingen.clear();
	continue; // try more weeks
      }
      break;
    }
    nlohmann::json data;
    data["stemmingen"] = stemmingen;
    data["weken"] = weeks;
    inja::Environment e;
    e.set_html_autoescape(true); 

    res.set_content(e.render_file("./partials/stemmingen.html", data), "text/html");
  });

  sws.d_svr.Post("/search", [](const httplib::Request &req, httplib::Response &res) {
    string term = req.get_file_value("q").content;
    string twomonths = req.get_file_value("twomonths").content;
    string soorten = req.get_file_value("soorten").content;
    string limit =  "";
    if(twomonths=="true") {
      limit = getDateDBFormat(time(0) - 2 * 30 * 86400);
    }

    string origterm = term;
    term = convertToSQLiteFTS5(term);
    SQLiteWriter idx("tkindex.sqlite3", SQLWFlag::ReadOnly);
    idx.query("ATTACH DATABASE 'tk.sqlite3' as meta");
    idx.query("ATTACH DATABASE 'oo.sqlite3' as oo");
    idx.query("ATTACH DATABASE 'ic.sqlite3' as ic");
    
    static auto s_uc = make_shared<int>(0);
    cout<<"Search: '"<<term<<"', limit '"<<limit<<"', soorten: '"<<soorten<<"', " <<
      s_uc.use_count()<<" ongoing, origterm: "<<origterm<<endl;
    DTime dt;
    dt.start();

    int mseclimit = 10000;

    shared_ptr<int> uc = s_uc;
    
    if(s_uc.use_count() > 8) {
      mseclimit = 1000;
      fmt::print(">6 searchs ongoing, limiting to {}\n", mseclimit);
    }
    else if(s_uc.use_count() > 5) {
      mseclimit = 2000;
      fmt::print(">3 searchs ongoing, limiting to {}\n", mseclimit);
    }

    SearchHelper sh(idx);

    set<string> categories;
    set<string> sorts;
    if(soorten=="activiteiten") {
      categories.insert("Activiteit");
    } else if(soorten=="moties") {
      categories.insert("Document");
      sorts.insert("Motie");
    } else if(soorten=="vragenantwoorden") {
      categories.insert("Document");
      sorts.insert("Schriftelijke vragen");
      sorts.insert("Antwoord schriftelijke vragen");
      sorts.insert("Antwoord schriftelijke vragen (nader)");
    }

    fmt::print("Categories: {}\n", categories);
    fmt::print("Sorts: {}\n", sorts);

    auto sres = sh.search(term, categories, sorts, limit, mseclimit, 280);
    nlohmann::json results = nlohmann::json::array();
    for(const auto& r : sres) {
      results.push_back(nlohmann::json({
	    {"nummer", r.nummer},
	    {"datum", r.datum},
	    {"score", r.score},
	    {"category", r.categorie},
	    {"onderwerp", r.onderwerp},
	    {"snip", r.snippet},
	    {"relurl", r.relurl},
	    {"bijgewerkt", r.bijgewerkt},
	    {"persoonnummer", r.persoonnummer}
	  }));
    }
    
    // soorten!
    auto usec = dt.lapUsec();
    fmt::print("Got {} matches in {} msec\n", results.size(), usec/1000.0);
    g_stats.searchUsec += usec;
    nlohmann::json response=nlohmann::json::object();
    response["results"]= results;

    response["milliseconds"] = usec/1000.0;
    res.set_content(response.dump(), "application/json");
  });

  sws.d_svr.Get("/custom.css", [&args](const httplib::Request &req, httplib::Response &res) {
    inja::Environment e;

    nlohmann::json j = {{"dev", args["dev"] == true}};

    res.set_content(e.render_file("./partials/custom.css", j), "text/css; charset=utf-8");
  });

  auto addMetric = [](ostringstream& ret, std::string_view key, std::string_view desc, std::string_view kind, const auto& value)
  {
    ret << "# HELP tkserv_" << key << " " <<desc <<endl;
    ret << "# TYPE tkserv_"<< key << " " << kind <<endl;
    ret<<"tkserv_"<<key<<" "<< std::fixed<< value <<endl;
  };


  sws.wrapGet({}, "/lastupdates", [&](auto& cr) {
    auto tstamp = cr.tp.getLease()->queryT("select * from meta where name='lastupdate'");
    nlohmann::json response=nlohmann::json::object();
    for(auto& ts: tstamp) {
      time_t t = get<int64_t>(ts["value"]);
      response[eget(ts,"source")]["absolute"] = t;
      response[eget(ts,"source")]["relative"] = time(0) - t;
    }
    
    for(const auto& fname: {"xml.sqlite3"}) {
      SQLiteWriter sqlw(fname, SQLWFlag::ReadOnly);
      tstamp = sqlw.queryT("select * from meta where name='lastupdate'");
      for(auto& ts: tstamp)  {
	time_t t = get<int64_t>(ts["value"]);
	response[eget(ts,"source")]["absolute"] = t;
	response[eget(ts,"source")]["relative"] = time(0) - t;
      }
    }
    return make_pair<string,string>(response.dump(), "application/json");
  });
  
  sws.wrapGet({}, "/metrics", [&](auto& cr) {
    ostringstream os;
    addMetric(os, "hits", "hits", "counter", g_stats.hits);
    addMetric(os, "latency_usec", "total latency in microseconds", "counter", g_stats.usec);
    addMetric(os, "etaghits", "etag hits", "counter", g_stats.etagHits);
    addMetric(os, "searchUsec", "search microseconds", "counter", g_stats.searchUsec);
    addMetric(os, "http2xx", "2xx error codes", "counter", g_stats.http2xx);
    addMetric(os, "http3xx", "3xx error codes", "counter", g_stats.http3xx);
    addMetric(os, "http4xx", "4xx error codes", "counter", g_stats.http4xx);
    addMetric(os, "http5xx", "5xx error codes", "counter", g_stats.http5xx);
    addMetric(os, "maxdb", "maximum number of concurrent db queries", "gauge", cr.tp.d_maxout);

    auto row = cr.lsqw.query("select count(1) c from users");
    addMetric(os, "numusers", "Number of user accounts", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.lsqw.query("select count(1) c from scanners");
    addMetric(os, "numscanners", "Number of scanners", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.lsqw.query("select count(1) c from userInvite");
    addMetric(os, "numinvites", "Number of user invites", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.lsqw.query("select count(1) c from sessions");
    addMetric(os, "numsessions", "Number of user sessions", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.lsqw.query("select count(1) c from sentNotification");
    addMetric(os, "numnotifications", "Number of sent notifications", "gauge", get<int64_t>(row[0]["c"]));

    row = cr.lsqw.query("select count(1) c from emissions");
    addMetric(os, "numemissions", "Number of (email) emissions", "gauge", get<int64_t>(row[0]["c"]));

    
    row = cr.tp.getLease()->queryT("select count(1) c from Document");
    addMetric(os, "numdocs", "Number of Document", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.tp.getLease()->queryT("select count(1) c from Verslag");
    addMetric(os, "numverslagen", "Number of Verslag", "gauge", get<int64_t>(row[0]["c"]));
    row = cr.tp.getLease()->queryT("select count(1) c from Activiteit");
    addMetric(os, "numactiviteiten", "Number of Activiteit", "gauge", get<int64_t>(row[0]["c"]));

    addMetric(os, "uptime", "Seconds of uptime", "gauge",  time(0) - g_starttime);
    
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    double sec = usage.ru_utime.tv_sec + usage.ru_utime.tv_usec/1000000.0 + usage.ru_stime.tv_sec + usage.ru_stime.tv_usec/1000000.0;
    addMetric(os, "cpuselfmsec" , "Number of self CPU milliseconds", "counter", 1000.0 * sec);
    getrusage(RUSAGE_CHILDREN, &usage);
    sec= usage.ru_utime.tv_sec + usage.ru_utime.tv_usec/1000000.0 + usage.ru_stime.tv_sec + usage.ru_stime.tv_usec/1000000.0;
    addMetric(os, "cpuchildrenmsec" , "Number of child CPU milliseconds", "counter", 1000.0 * sec);

    addMetric(os, "failed_session_join", "Failed attempts to join an existing session", "counter", cr.stats.failedSessionJoin);
    addMetric(os, "successful_session_join", "Successful attempts to join an existing session", "counter", cr.stats.successfulSessionJoin);
    addMetric(os, "session_join_invite", "Emailed invites to join an existing session", "counter", cr.stats.sessionJoinInvite);

    addMetric(os, "sqlite_execs", "Number of executed prepared SQLite queries", "counter", (uint64_t)MiniSQLite::s_execs);
    addMetric(os, "sqlite_fullscans", "Number of SQLite fullscan steps", "counter", (uint64_t)MiniSQLite::s_fullscans);
    addMetric(os, "sqlite_sorts", "Number of SQLite sort operations", "counter", (uint64_t)MiniSQLite::s_sorts);
    addMetric(os, "sqlite_autoindexes", "Number of SQLite autoindex operations", "counter", (uint64_t)MiniSQLite::s_autoindexes);

    int ulim=1;
    for(unsigned int n=0; n < g_stats.lats.size() -1; ++n) {
      addMetric(os, "lat_lt_"+to_string(ulim), "Queries with latency less than "+to_string(ulim)+" msec", "counter", (uint64_t)g_stats.lats[n]);
      ulim *= 2;
    }
    addMetric(os, "lat_gt_"+to_string(ulim/2), "Queries with latency more than "+to_string(ulim/2)+" msec", "counter", (uint64_t)g_stats.lats[g_stats.lats.size()-1]);
    return make_pair<string,string>(os.str(), "text/plain");
  });
  
  sws.d_svr.set_exception_handler([](const auto& req, auto& res, std::exception_ptr ep) {
    auto fmt = "<h1>Error 500</h1><p>%s</p>";
    string buf, bufplain;
    try {
      std::rethrow_exception(ep);
    } catch (std::exception &e) {
      buf = fmt::sprintf(fmt, htmlEscape(e.what()));
      bufplain = e.what();
    } catch (...) { 
      bufplain = buf = "Unknown exception";
    }
    cout<<"Error: '"<<bufplain<<"'"<<endl;
    res.set_content(buf, "text/html");
    res.status = 500; 
  });

  sws.d_svr.set_error_handler([](const auto& req, auto& res) {
    inja::Environment e;
    e.set_html_autoescape(true);
    nlohmann::json data;
    string error = fmt::format("Error {} {} @ {}", res.status, httplib::status_message(res.status), time(0));
    data["error"] = error;
      
    cout<<"Error: "<<req.path<<" '"<< error <<"'"<<endl;
    res.set_content(e.render_file("./partials/error.html", data), "text/html");
  });
  
  TimeKeeper<httplib::Request> tk;
  
  sws.d_svr.set_pre_routing_handler([&tp, &tk](const auto& req, auto& res) {
    /*
    fmt::print("Req: {} {} {} max-db {} {}\n", req.path, req.params, req.has_header("User-Agent") ? req.get_header_value("User-Agent") : "",
	       (unsigned int)tp.d_maxout, (void*)&req);
    */
    tk.report(&req);
    return httplib::Server::HandlerResponse::Unhandled;
  });
  
  sws.d_svr.set_post_routing_handler([&tp, &tk](const auto& req, auto& res) {
    auto msec = tk.getMsec(&req);
    g_stats.usec += 1000.0*msec;
    unsigned int off=0;
    if(msec < 1)
      off=0;
    else if(msec < 2)
      off=1;
    else if(msec < 4)
      off=2;
    else if(msec < 8)
      off=3;
    else if(msec < 16)
      off=4;
    else if(msec < 32)
      off=5;
    else if(msec < 64)
      off=6;
    else if(msec < 128)
      off=7;
    else if(msec < 256)
      off=8;
    else if(msec < 512)
      off=9;
    else if(msec < 1024)
      off=10;
    else
      off=11;
    g_stats.lats[off]++;
    
    fmt::print("Req: {} {} {} max-db {} {} msec\n", req.path, req.params, req.has_header("User-Agent") ? req.get_header_value("User-Agent") : "",
	       (unsigned int)tp.d_maxout, msec);

    res.set_header("Content-Security-Policy", "frame-ancestors 'self';");

    if(endsWith(req.path, ".js") || endsWith(req.path, ".css"))
      res.set_header("Cache-Control", "max-age=3600");

    // Allow conditional GET and HEAD for all requests: if browsers, proxies or bots already have
    // a response cached that is bytewise identical to what we've just generated, don't resend it.
    // note that files served directly by httplib don't have a body, so let's not hash that
    if(res.status == 200 && res.body.size() && (req.method == "GET" || req.method == "HEAD") && !res.has_header("ETag")) {
      string etag = fmt::format("\"{:x}-{}\"", hash<string>{}(res.body), res.body.size());
      res.set_header("ETag", etag);

      if(req.get_header_value("If-None-Match", "") == etag) {
        res.set_content("", "");
        res.headers.erase("Content-Type");
        res.status = 304;
	g_stats.etagHits++;
      }
    }
    g_stats.hits++;
    if(res.status >= 200 && res.status < 300)
      g_stats.http2xx++;
    else if(res.status >= 300 && res.status < 400)
      g_stats.http3xx++;
    else if(res.status >= 400 && res.status < 500)
      g_stats.http4xx++;

    if(res.status >= 500 && res.status < 600)
      g_stats.http5xx++;
  });

  sws.d_svr.set_payload_max_length(1024 * 1024); // 1MB
  
  string root = args.get<string>("root");
  sws.d_svr.set_mount_point("/", root);
  int port = args.get<int>("port");
  
  fmt::print("Listening on port {} serving html from {}, using {} threads\n",
	     port, root, CPPHTTPLIB_THREAD_POOL_COUNT);

  sws.d_svr.set_socket_options([](socket_t sock) {
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
	       reinterpret_cast<const void *>(&yes), sizeof(yes));
  });
  
  sws.d_svr.listen("0.0.0.0", port);
  fmt::print("Exiting - {}\n", strerror(errno));
}



/*
static string getPDFForDocx(const std::string& id)
{
  if(isPresentNonEmpty(id, "doccache", ".pdf") && cacheIsNewer(id, "doccache", ".pdf", "docs")) {
    string fname = makePathForId(id, "doccache", ".pdf");
    string ret = getContentsOfFile(fname);
    if(!ret.empty()) {
      fmt::print("Had a cache hit for {} PDF\n", id);
      return ret;
    }
    // otherwise fall back to normal process
  }
  // 
  string fname = makePathForId(id);
  string command = fmt::format("pandoc -s --metadata \"margin-left:1cm\" --metadata \"margin-right:1cm\" -V fontfamily=\"dejavu\"  --variable mainfont=\"DejaVu Serif\" --variable sansfont=Arial --pdf-engine=xelatex -f docx -t pdf '{}'",
			  fname);
  FILE* pfp = popen(command.c_str(), "r");
  if(!pfp)
    throw runtime_error("Unable to perform conversion for '"+command+"': "+string(strerror(errno)));
  
  shared_ptr<FILE> fp(pfp, pclose);
  char buffer[4096];
  string ret;
  for(;;) {
    int len = fread(buffer, 1, sizeof(buffer), fp.get());
    if(!len)
      break;
    ret.append(buffer, len);
  }
  if(ferror(fp.get()))
    throw runtime_error("Unable to perform pandoc: "+string(strerror(errno)));

  string rsuffix ="."+to_string(getRandom64());
  string oname = makePathForId(id, "doccache", "", true);
  {
    auto out = fmt::output_file(oname+rsuffix);
    out.print("{}", ret);
  }
  if(rename((oname+rsuffix).c_str(), (oname+".pdf").c_str()) < 0) {
    unlink((oname+rsuffix).c_str());
    fmt::print("Rename of cached PDF failed\n");
  }
  
  return ret;
}
*/


  /*
  */
