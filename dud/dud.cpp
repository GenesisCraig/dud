/* dud.cpp
 * Craig H. Anderson - 2017 ©
 *
 * List the size and days since last modified of directories specified on the command line.  Sizes and
 * modification dates are calculated by recursively traversing the directories and accumulating the
 * size and recording the newest file/directory modified anywhere under the parent directory.
 *
 */

 // <todo>Add option to parse paths as possible client numbers and quesry BST for client / project status for archivability hinting.</todo>

#include "stdafx.h"
#include <iostream>
#include <iomanip>
#include <locale>
#include <thread>
#include <string>
#include <mutex>
#include <vector>
#include <ctime>
#include <filesystem>
#include <chrono>
#include <exception>
#include "dud.h"

using namespace std;
namespace fs = std::experimental::filesystem;
using namespace std::chrono_literals;
using namespace std::chrono;

/*
 *** Global Variables
 *
 */

 // For locking the <c>queue</c> vector
mutex queueLock;

// For locking the <c>result</c> vector
mutex resultLock;

// For locking the <c>cout</c> object so out printing doesn't get scrambled.
mutex coutLock;

// For locking <c>cerr</c> so worker error messages don't get scrambled.
mutex cerrLock;

// Vectors for 
vector<string> queue;
vector<string> result;
bool csvOut = false;
// <summary>Accessed by worker threads to compare directory ages against.  Set once in <c>main()</c>,
//		read many times in <c>getDirectoryInfo()</c></summary>
time_t now;

//<summary>Structure to hold informatio about a top-level directory passed to <c>dud</c> as a parameter.</summary>
struct DirInfo {
	string path;
	uintmax_t dirSizesB = 0; // 64-bit; long is only 32-bit on Windows
	int unsigned dirFileCount = 0;
	int unsigned dirDirCount = 0;
	int dirDaysStale = 0;
	string dirFlag = "";
};

void worker(short);
DirInfo getDirectoryInfo(const string&);
void printOutput(const DirInfo&, const string&);
string escapeCsvField(const string&);

// <summary>Prints usage to <c>out</c>: <c>cout</c> when asked for with -h, <c>cerr</c> when it's an error.</summary>
void printUsage(ostream& out)
{
	out << "Usage: dud.exe [--csv] dir1 [dir2 ...]\n"
		<< "       dud.exe -h | --help\n"
		<< "\n"
		<< "Recursively totals each directory and prints its file count, dir count,\n"
		<< "size (MB), and days since anything beneath it was modified. Flags it\n"
		<< "ARCHIVE when stale more than " << kMinStalenessDays << " days and larger than "
		<< kMinSizeMB / (1024 * 1024) << " MB.\n"
		<< "\n"
		<< "Options:\n"
		<< "  --csv        Print CSV (header row, no footer), e.g. dud.exe --csv f:\\* > out.csv\n"
		<< "  -h, --help   Show this message\n"
		<< "\n"
		<< "Wildcards are expanded one level deep, e.g. f:\\5*\n";
}

int main(int argc, char *argv[])
{
	unsigned int i;

	if (argc < 2) {
		printUsage(cerr);
		return 1;
	}

	//<remark>Store current time in global variable <c>now</c> for use in directory age calculations in all threads.</remark>
	time(&now);

	// Compare as string; argv[1] == "--csv" would compare char* pointers and never match.
	string firstArg = argv[1];
	int firstPathArg = 1;
	if (firstArg == "--csv") {
		csvOut = true;
		firstPathArg = 2;
	} else if (firstArg == "-h" || firstArg == "--help") {
		printUsage(cout);
		return 0;
	}

	unsigned long  const max_threads = 8;
	unsigned long  const hardware_threads = std::thread::hardware_concurrency();
	unsigned long  const num_threads = min(hardware_threads != 0 ? hardware_threads : 2, max_threads);

	vector<thread> threads(num_threads);

	for (int k = firstPathArg; k < argc; ++k) {
		string item = argv[k];
		size_t found = item.find("*");
		if (found != std::string::npos) {
			cerr << "Argument [" << k << "] '" << item << "',  has an unexpended wildcard and will be ignored\n";
		} else {
			queue.push_back(item);
		}
	}

	if (csvOut == true) {
		// No locale here: it would print 5120 as "5,120" and split the field.
		cout << "Path,Files,Dirs,Size (MB),Days Stale,Flag\n";
	} else {
		setlocale(LC_NUMERIC, "");
		locale loc("");
		cout.imbue(loc);
		cout << "\nUsing " << num_threads << " threads\n"
			<< "\nPath                                          Files    Dirs  Size (MB)  Days Stale\n"
			<< "---------------------------------------- ---------- ------- ---------- -----------\n";
	}

	high_resolution_clock::time_point tbegin = high_resolution_clock::now();

	// Generate an appropriate number of worker threads
	for (i = 0; i < num_threads; ++i) {
		threads[i] = thread(worker, i);
	}

	// Wait for threads to finish their work
	for (i = 0; i < num_threads; ++i) {
		threads[i].join();
	}
	high_resolution_clock::time_point tend = high_resolution_clock::now();

	//auto tduration = duration_cast<microseconds>((t3 - tbegin)).count();
	auto tduration = duration_cast<milliseconds>(tend - tbegin).count();
	// CSV is meant to be redirected to a file, so skip the footer there.
	if (csvOut == false) {
		cout << "\n\nTotal time elapsed: " << tduration << "ms\n";
	}
	return 0;
}

/** <summary>This is the worker thread that will grab work off the queue, perform it, then return for the next job.</summary>
*/
void worker(short myThreadNumber)
{
	bool gotIt = true;
	string myPath;
	while (gotIt == true) {
		queueLock.lock();
		if (queue.size() > 0) {
			myPath = queue.back();
			queue.pop_back();
		} else {
			gotIt = false;
		}
		queueLock.unlock();
		if (gotIt == true) {
			try {
				if (fs::exists(myPath)) {
					DirInfo thisDirectory = getDirectoryInfo(myPath);
					//cout << "\n Thread " << myThreadNumber << " got path " << myPath << endl;
					lock_guard<mutex> outputLock(coutLock);
					if (csvOut == true) {
						printOutput(thisDirectory, "csv");
					} else {
						printOutput(thisDirectory, "txt");
					}
				}
			}
			catch (const fs::filesystem_error& error) {
				lock_guard<mutex> errorLock(cerrLock);
				cerr << "Cannot scan '" << myPath << "': " << error.what() << '\n';
			}
			catch (const exception& error) {
				lock_guard<mutex> errorLock(cerrLock);
				cerr << "Cannot scan '" << myPath << "': " << error.what() << '\n';
			}
		}
	}
	return;
}

/** This is the primary effort generator that iterates through a directory structure and gathers information.
* @TODO move collecting the current time to a global variable, and then use it here for determining age.
*/
DirInfo getDirectoryInfo(const string& myPath)
{
	DirInfo d;
	d.path = myPath;

	time_t dirNewestTime;
	time_t thisFileTime;
	(time_t)0;
	dirNewestTime = (time_t)0;

	for (auto& p : fs::recursive_directory_iterator(
		myPath, fs::directory_options::skip_permission_denied)) {
		if (fs::is_regular_file(p)) {
			d.dirSizesB += fs::file_size(p);
			d.dirFileCount++;
			auto ftime = fs::last_write_time(p);
			thisFileTime = decltype(ftime)::clock::to_time_t(ftime);
			if (thisFileTime > dirNewestTime) {
				dirNewestTime = thisFileTime;
			}
		} else if (fs::is_directory(p)) {
			d.dirSizesB += 512;
			d.dirDirCount++;
			auto ftime = fs::last_write_time(p);
			thisFileTime = decltype(ftime)::clock::to_time_t(ftime);
			if (thisFileTime > dirNewestTime) {
				dirNewestTime = thisFileTime;
			}
		}
	}

	d.dirDaysStale = (int)round(difftime(now, dirNewestTime) / 60 / 60 / 24);

	if (d.dirDaysStale > kMinStalenessDays && d.dirSizesB > kMinSizeMB) {
		d.dirFlag = "ARCHIVE";
	}
	return d;
};

string escapeCsvField(const string& field)
{
	string escaped = field;
	size_t firstVisible = 0;
	while (firstVisible < escaped.size()) {
		unsigned char ch = static_cast<unsigned char>(escaped[firstVisible]);
		if (ch > 32 && ch != 127) {
			break;
		}
		++firstVisible;
	}
	if (firstVisible < escaped.size() &&
		(escaped[firstVisible] == '=' || escaped[firstVisible] == '+' ||
		escaped[firstVisible] == '-' || escaped[firstVisible] == '@')) {
		escaped.insert(escaped.begin(), '\'');
	}
	size_t position = 0;
	while ((position = escaped.find('"', position)) != string::npos) {
		escaped.replace(position, 1, "\"\"");
		position += 2;
	}
	return escaped;
}

/** Prints output to the console
*/
void printOutput(const DirInfo& d, const string& format)
{
	if (format == "txt") {
		cout.imbue(std::locale(""));
		cout << std::setprecision(2) << fixed;
		cout << left << setw(40) << d.path << right
			<< setw(11) << d.dirFileCount
			<< setw(8) << d.dirDirCount;
		cout << setw(11) << setprecision(2) << fixed << (d.dirSizesB / (1024.0 * 1024.0));
		cout << setw(12) << d.dirDaysStale
			<< setw(10) << d.dirFlag << endl;
	} else {
		cout << "\"" << escapeCsvField(d.path) << "\"," << d.dirFileCount << "," << d.dirDirCount << ",";
		cout << setprecision(2) << fixed << (d.dirSizesB / (1024.0 * 1024.0)) << ",";
		cout << d.dirDaysStale << "," << d.dirFlag << endl;
	}
};