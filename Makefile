include $(TOPDIR)/rules.mk

PKG_NAME:=leasewatch
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=MIT

include $(INCLUDE_DIR)/package.mk

define Package/leasewatch
  SECTION:=net
  CATEGORY:=Network
  TITLE:=DHCP lease change watcher
endef

define Package/leasewatch/description
  Watches dnsmasq's lease file, logs add/renew/remove/expire
  events to syslog, and atomically publishes active leases to a state
  file. Runs as a procd service configured through UCI.
endef

define Package/leasewatch/conffiles
/etc/config/leasewatch
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/leasewatch.c ./src/Makefile $(PKG_BUILD_DIR)/
endef

define Package/leasewatch/install
	$(INSTALL_DIR) $(1)/usr/bin $(1)/etc/init.d $(1)/etc/config
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/leasewatch $(1)/usr/bin/
	$(INSTALL_BIN) ./files/leasewatch.init $(1)/etc/init.d/leasewatch
	$(INSTALL_CONF) ./files/leasewatch.config $(1)/etc/config/leasewatch
endef

$(eval $(call BuildPackage,leasewatch))
