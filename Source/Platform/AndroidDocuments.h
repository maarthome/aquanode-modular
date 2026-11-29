#pragma once
//==============================================================================
// Android: writing into a document the system's picker handed back.
//
// JUCE opens a picked document for writing with ContentResolver's plain "w"
// mode. Since Android 10 some document providers no longer cut the file to
// length in that mode, so writing a shorter file over a longer one (saving a
// patch over an older, bigger one) leaves the old file's tail behind it - and
// a zip with someone else's tail opens as the old patch, or not at all. This
// opens the document with "wt" (write, truncate) instead, falling back to
// JUCE's own stream when a provider refuses that mode.
//
// aqp::files::writeDocument (below) is the one way the app, its modules and
// every merged plugin save into a document the save picker handed back; the
// merged plugins' save pickers (AndroidFileChooserShim.h) use it too, and list
// picked folders with listChildren. Any thread (JNI attaches it).
//==============================================================================
#include <JuceHeader.h>
#include <map>

namespace aqp::android
{
   #if JUCE_ANDROID
    // A document inside a folder the folder picker handed back
    struct ChildDocument
    {
        juce::URL url;            // the child, as a document of the picked tree
        juce::String name, mime;
        juce::int64 size { -1 };  // -1: the provider did not say
        bool isFolder { false };
    };

    // What a picked folder holds (a tree from the folder picker, or a folder
    // inside one), straight from the document provider. JUCE 9's
    // AndroidDocumentIterator walks the folder as a plain path instead, which
    // the app may not read under scoped storage - so a picked folder looked
    // empty. `problem` says what went wrong when the list is empty for a reason.
    std::vector<ChildDocument> listChildren (const juce::URL& folder, juce::String* problem = nullptr);

    // empty when it worked, otherwise what went wrong
    juce::String replaceDocument (const juce::URL& document, const void* data, size_t size);
    // the same, from a file (a rendered sound: too big to hold in memory)
    juce::String replaceDocument (const juce::URL& document, const juce::File& source);
   #endif

    // The patterns to give Android's document picker for a chooser's
    // "*.json;*.fxb" list. The picker shows only the documents whose type
    // matches the patterns' MIME types, and a format with no well-known type
    // (.fxb, .syx, .fxp, a plugin's own .aqua) has none: its documents would be
    // greyed out even with "*.fxb" in the list. So the picker is only filtered
    // when every pattern has a type it knows; otherwise (empty) it shows every
    // document and the loader checks what it was given. Other platforms filter
    // by extension and keep the list.
    inline juce::String pickerPatterns (const juce::String& patterns)
    {
       #if JUCE_ANDROID
        static const juce::StringArray known { "wav", "aif", "aiff", "flac", "ogg", "mp3", "m4a", "mid", "midi",
                                               "json", "txt", "xml", "zip", "png", "jpg", "jpeg" };
        for (auto w : juce::StringArray::fromTokens (patterns, ";,", ""))
        {
            w = w.trim();
            if (w.isEmpty())
                continue;
            if (! w.startsWith ("*.") || ! known.contains (w.substring (2).toLowerCase()))
                return {};
        }
       #endif
        return patterns;
    }

    // what a file's first bytes say it is ("wav", "mp3", "aqua" for a zip,
    // "xml", ...), or empty when they say nothing known
    inline juce::String sniffExtension (const void* data, size_t size)
    {
        auto* b = static_cast<const unsigned char*> (data);
        auto is = [b, size] (size_t at, const char* magic)
        {
            const auto n = std::strlen (magic);
            return size >= at + n && std::memcmp (b + at, magic, n) == 0;
        };
        if (b == nullptr || size < 4) return {};
        if (is (0, "RIFF") && (is (8, "WAVE")))                     return "wav";
        if (is (0, "RF64") || is (0, "BW64"))                       return "wav";
        if (is (0, "FORM") && (is (8, "AIFF") || is (8, "AIFC")))  return "aiff";
        if (is (0, "fLaC"))                                         return "flac";
        if (is (0, "OggS"))                                         return "ogg";
        if (is (0, "ID3"))                                          return "mp3";
        if (b[0] == 0xff && (b[1] & 0xe0) == 0xe0 && (b[1] & 0x06) != 0) return "mp3";   // an MPEG audio frame
        if (is (0, "MThd"))                                         return "mid";
        if (is (0, "CcnK") && size >= 12)                           return (is (8, "FBCh") || is (8, "FxBk")) ? "fxb" : "fxp";   // a VST bank / preset
        if (b[0] == 0xf0)                                           return "syx";
        if (is (0, "PK\x03\x04") || is (0, "PK\x05\x06"))         return "zip";
        if (is (0, "VC2!"))                                         return "state";      // a JUCE plugin state
        // text: skip a byte-order mark and white space, then '<' is XML, '{' JSON
        size_t i = is (0, "\xef\xbb\xbf") ? 3 : 0;
        while (i < size && i < 256 && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n')) ++i;
        if (i < size && b[i] == '<') return "xml";
        if (i < size && b[i] == '{') return "json";
        return {};
    }
}

//==============================================================================
// Saving into, and reading from, what the user picked - the one way for the
// app, its modules and every plugin, on every platform.
//
// Android (the Storage Access Framework): the save picker creates a document
// and hands back its content:// address; the bytes go in through the content
// resolver, opened "wt" (written and cut to length - a provider may not cut
// the file in plain "w", and a shorter file saved over a longer one then
// keeps the old one's tail), with JUCE's own stream as the fallback for a
// provider that refuses "wt". The address is never used as a path: Android
// calls a document in shared storage a local file (/storage/emulated/0/...)
// that the app may not open itself. Reading goes through the document API's
// stream, then the address's own.
// Desktop: the file itself.
//
// writeDocument: empty when it worked, otherwise what went wrong. Any thread.
//==============================================================================
namespace aqp::files
{
    inline juce::String writeDocument (const juce::URL& target, const void* data, size_t size)
    {
        if (target.isEmpty()) return "no file was chosen";
        if (data == nullptr || size == 0) return "there was nothing to write";
       #if JUCE_ANDROID
        if (target.getScheme() != "file")
            return aqp::android::replaceDocument (target, data, size);
       #endif
        if (target.isLocalFile())
            return target.getLocalFile().replaceWithData (data, size) ? juce::String() : juce::String ("the file could not be written");
        if (auto out = target.createOutputStream())
            return out->write (data, size) ? juce::String() : juce::String ("writing failed");
        return "the file could not be opened for writing";
    }

    inline juce::String writeDocument (const juce::URL& target, const juce::File& source)
    {
        if (target.isEmpty()) return "no file was chosen";
        if (! source.existsAsFile() || source.getSize() == 0) return "there was nothing to write";
       #if JUCE_ANDROID
        if (target.getScheme() != "file")
            return aqp::android::replaceDocument (target, source);
       #endif
        if (target.isLocalFile())
        {
            const auto dest = target.getLocalFile();
            if (dest == source) return {};
            return source.copyFileTo (dest) ? juce::String() : juce::String ("the file could not be written");
        }
        juce::FileInputStream in (source);
        if (in.failedToOpen()) return "the file could not be read";
        if (auto out = target.createOutputStream())
            return out->writeFromInputStream (in, -1) == source.getSize() ? juce::String() : juce::String ("writing failed");
        return "the file could not be opened for writing";
    }

    // the picked document's bytes; empty when it worked, otherwise what went wrong
    inline juce::String readDocument (const juce::URL& source, juce::MemoryBlock& out)
    {
        out.reset();
        if (source.isEmpty()) return "no file was chosen";
        std::unique_ptr<juce::InputStream> in;
       #if JUCE_ANDROID
        if (source.getScheme() != "file")
            if (auto doc = juce::AndroidDocument::fromDocument (source); doc.hasValue())
                in = doc.createInputStream();
       #endif
        if (in == nullptr && source.isLocalFile() && source.getLocalFile().existsAsFile())
            in = source.getLocalFile().createInputStream();
        if (in == nullptr)
            in = source.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress));
        if (in == nullptr) return "the file could not be opened";
        in->readIntoMemoryBlock (out);
        return out.getSize() > 0 ? juce::String() : juce::String ("the file is empty");
    }

    //==========================================================================
    // (7.1.2) A picked folder works on a copy (AndroidFileChooserShim.h): what a
    // plugin then writes into the copy (an export) goes back into the folder. Which
    // files those are was told by the clock - written after the copy was made - but
    // a file's time counts whole seconds on Android (and Linux), and an export that
    // takes less than one (a drum loop's slices) left every file "as old as the
    // copy": nothing went back, the folder stayed empty. Now each copy is noted as
    // it is made (its size and contents) and dated far back; afterwards a file is
    // new if it was not copied, changed if its size, date or - only when those are
    // all the same - its contents differ.
    struct FolderSnapshot
    {
        // the date a copy gets (2000-01-01): no file a plugin writes is that old
        static juce::Time copiedTime() { return juce::Time ((juce::int64) 946684800000); }

        // a file newly copied in: noted, and dated back
        void noteCopied (const juce::File& f, const void* data, size_t size)
        {
            Entry e;
            e.size = (juce::int64) size;
            e.hash = hashOf (data, size);
            e.dated = f.setLastModificationTime (copiedTime()) && f.getLastModificationTime() == copiedTime();
            e.time = f.getLastModificationTime().toMilliseconds();
            entries[f.getFullPathName()] = e;
        }

        // written (or rewritten) since it was noted
        bool isNewOrChanged (const juce::File& f) const
        {
            const auto it = entries.find (f.getFullPathName());
            if (it == entries.end())
                return true;
            const auto& e = it->second;
            if (f.getSize() != e.size)
                return true;
            if (f.getLastModificationTime().toMilliseconds() != e.time)
                return true;
            if (e.dated)
                return false;   // (still the date it was given: nobody wrote it)
            juce::MemoryBlock mb;   // (it could not be dated back: its contents tell)
            if (! f.loadFileAsData (mb))
                return true;
            return hashOf (mb.getData(), mb.getSize()) != e.hash;
        }

        size_t size() const { return entries.size(); }

    private:
        struct Entry { juce::int64 size { 0 }, time { 0 }; juce::uint64 hash { 0 }; bool dated { false }; };

        // FNV-1a, 64 bits: enough to tell a file from what it was
        static juce::uint64 hashOf (const void* data, size_t size)
        {
            juce::uint64 h = 14695981039346656037ull;
            const auto* p = static_cast<const juce::uint8*> (data);
            for (size_t i = 0; i < size; ++i) { h ^= p[i]; h *= 1099511628211ull; }
            return h;
        }
        std::map<juce::String, Entry> entries;
    };
}
