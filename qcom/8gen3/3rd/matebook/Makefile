all: 
	mkdir -p build
	cd drivers/himaxd; $(MAKE)
	cd drivers/rtc; $(MAKE)
	cd drivers/powerd; $(MAKE)
	cd drivers/keysd; $(MAKE)
	cd drivers/camd; $(MAKE)
	cd drivers/vpud; $(MAKE)

clean:	
	cd drivers/himaxd; $(MAKE) clean
	cd drivers/rtc; $(MAKE) clean
	cd drivers/powerd; $(MAKE) clean
	cd drivers/keysd; $(MAKE) clean
	cd drivers/camd; $(MAKE) clean
	cd drivers/vpud; $(MAKE) clean
	rm -fr build
