# WordNet dictionary

`make-stardict.py` converts the WordNet 3.0 database into a StarDict dictionary that Pagewren's
Define action reads. WordNet itself is not stored in this repository.

    # get WordNet 3.0 from Princeton and unpack it
    curl -LO https://wordnetcode.princeton.edu/3.0/WordNet-3.0.tar.gz
    tar xzf WordNet-3.0.tar.gz
    # convert, and install for the current user
    python3 data/wordnet/make-stardict.py WordNet-3.0/dict ~/.local/share/pagewren/dictionaries/wordnet

Or let CMake do it at build time: `cmake -DPAGEWREN_WORDNET_DIR=WordNet-3.0/dict ...` builds the dictionary and
installs it to `<datadir>/pagewren/dictionaries/wordnet` together with `LICENSE`.

The result is about 11 MB (147,306 entries, 4,063 irregular forms such as "mice" and "went").

WordNet 3.0 is Copyright 2006 Princeton University and is distributed under the licence in `LICENSE`
(a copy of the file shipped in the Princeton distribution). The licence requires that it appear on all
copies, so keep it next to the dictionary files.
