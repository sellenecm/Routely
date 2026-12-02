CXX ?= clang++
CXXFLAGS = -std=c++17 -O2 -Wall -pthread

airtravel: main.cpp
	$(CXX) $(CXXFLAGS) main.cpp -o airtravel

run: airtravel
	./airtravel

clean:
	rm -f airtravel
