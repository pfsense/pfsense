<?php
/*
 * pkg-utils.inc
 *
 * part of pfSense (https://www.pfsense.org)
 * Copyright (c) 2005-2006 Colin Smith (ethethlay@gmail.com)
 * Copyright (c) 2004-2013 BSD Perimeter
 * Copyright (c) 2013-2016 Electric Sheep Fencing
 * Copyright (c) 2014-2026 Rubicon Communications, LLC (Netgate)
 * All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

require_once("globals.inc");
require_once("service-utils.inc");
require_once("/usr/local/www/includes/functions.inc.php");
require_once("xmlparse.inc");
require_once("pfsense-utils.inc");

if (!function_exists("pkg_debug")) {
	/* set up logging if needed */
	function pkg_debug($msg) {
		global $g, $fd_log;

		if (!g_get('debug')) {
			return;
		}

		if (!$fd_log) {
			$fd_log = fopen("{$g['tmp_path']}/pkg_mgr_debug.log",
			    "w");
		}

		if (!$fd_log) {
			update_status(gettext("Warning, could not open log " .
			    "for writing.") . "\n");
			return;
		}
		@fwrite($fd_log, $msg);
	}
}

/* Validate if pkg name is valid */
function pkg_valid_name($pkgname) {
	global $g;

	$pattern = "/^{$g['pkg_prefix']}[a-zA-Z0-9\.\-_]+$/";
	return preg_match($pattern, $pkgname);
}

/* Remove pkg_prefix or flavor_prefix from package name if it's present */
function pkg_remove_prefix(&$pkg_name) {
	$pres = [g_get('pkg_prefix')];
	if (!is_null(g_get('flavor_prefix'))) {
		$pres[] = g_get('flavor_prefix');
	}
	foreach ( $pres as $pre) {
		if (str_starts_with($pkg_name, $pre)) {
			$pkg_name = substr($pkg_name, strlen($pre));
			break;
		}
	}
}

/* Execute pkg update when it's necessary */
function pkg_update($force = false) {
	global $g;

	return pkg_call("update" . ($force ? " -f" : ""));
}

/* return an array with necessary environment vars for pkg */
function pkg_env($extra_env = array()) {
	global $g;

	$user_agent = g_get('product_label') . '/' . g_get('product_version');
	if (!config_path_enabled('system','do_not_send_uniqueid')) {
		$user_agent .= ':' . system_get_uniqueid();
	}

	$pkg_env_vars = array(
		"LANG" => "C",
		"HTTP_USER_AGENT" => $user_agent,
		"ASSUME_ALWAYS_YES" => "true",
		"FETCH_TIMEOUT" => 5,
		"FETCH_RETRY" => 2
	);

	$http_proxy = config_get_path('system/proxyurl');
	$http_proxyport = config_get_path('system/proxyport');
	if (!empty($http_proxy)) {
		if (!empty($http_proxyport)) {
			$http_proxy .= ':' . $http_proxyport;
		}
		$pkg_env_vars['HTTP_PROXY'] = $http_proxy;

		$proxyuser = config_get_path('system/proxyuser');
		$proxypass = config_get_path('system/proxypass');
		if (!empty($proxyuser) && !empty($proxypass)) {
			$pkg_env_vars['HTTP_PROXY_AUTH'] = $proxyuser . ":" . $proxypass;
		}
	}

#	if (config_path_enabled('system','use_mfs_tmpvar') &&
#	    !file_exists("/conf/ram_disks_failed")) {
#		$pkg_env_vars['PKG_DBDIR'] = '/root/var/db/pkg';
#		$pkg_env_vars['PKG_CACHEDIR'] = '/root/var/cache/pkg';
#	}

	foreach ($extra_env as $key => $value) {
		$pkg_env_vars[$key] = $value;
	}

	return $pkg_env_vars;
}

/* Execute a pkg call */
function pkg_call($params, $mute = false, $extra_env = array()) {
	if (empty($params)) {
		return false;
	}

	$descriptorspec = array(
		1 => array("pipe", "w"), /* stdout */
		2 => array("pipe", "w")	 /* stderr */
	);

	pkg_debug("pkg_call(): {$params}\n");
	$process = proc_open("/usr/local/sbin/pkg-static {$params}",
	    $descriptorspec, $pipes, '/', pkg_env($extra_env));

	if (!is_resource($process)) {
		return false;
	}

	stream_set_blocking($pipes[1], 0);
	stream_set_blocking($pipes[2], 0);

	/* XXX: should be a tunable? */
	$timeout = 60; // seconds
	$error_log = '';

	do {
		$write = array();
		$read = array($pipes[1], $pipes[2]);
		$except = array();

		$stream = @stream_select($read, $write, $except, $timeout);
		if ($stream !== FALSE && $stream > 0) {
			foreach ($read as $pipe) {
				$content = stream_get_contents($pipe);
				if ($content == '') {
					continue;
				}
				if ($pipe === $pipes[1]) {
					if (!$mute) {
						update_status($content);
					}
					flush();
				} else if ($pipe === $pipes[2]) {
					$error_log .= $content;
				}
			}
		}

		$status = proc_get_status($process);
	} while ($status['running']);

	fclose($pipes[1]);
	fclose($pipes[2]);
	proc_close($process);


	$rc = $status['exitcode'];

	pkg_debug("pkg_call(): rc = {$rc}\n");
	if ($rc == 0) {
		return true;
	}

	pkg_debug("pkg_call(): error_log\n{$error_log}\n");
	if (!$mute) {
		update_status("\n\n" . sprintf(gettext("ERROR!!! An error " .
		    "occurred on pkg execution (rc = %d) with parameters " .
		    "'%s':"), $rc, $params) . "\n" . $error_log . "\n");
	}

	return false;
}

/* Execute pkg with $params, fill stdout and stderr and return pkg rc */
function pkg_exec($params, &$stdout, &$stderr, $extra_env = array()) {
	if (empty($params)) {
		return -1;
	}

	$descriptorspec = array(
		1 => array("pipe", "w"), /* stdout */
		2 => array("pipe", "w")	 /* stderr */
	);


	pkg_debug("pkg_exec(): {$params}\n");
	$process = proc_open("/usr/local/sbin/pkg-static {$params}",
	    $descriptorspec, $pipes, '/', pkg_env($extra_env));

	if (!is_resource($process)) {
		return -1;
	}

	$stdout = '';
	while (($l = fgets($pipes[1])) !== FALSE) {
		$stdout .= $l;
	}
	fclose($pipes[1]);

	$stderr = '';
	while (($l = fgets($pipes[2])) !== FALSE) {
		$stderr .= $l;
	}
	fclose($pipes[2]);


	return proc_close($process);
}

/* Compare 2 pkg versions and return:
 * '=' - versions are the same
 * '>' - $v1 > $v2
 * '<' - $v1 < $v2
 * '?' - Error
 */
function pkg_version_compare($v1, $v2) {
	if (empty($v1) || empty($v2)) {
		return '?';
	}

	$rc = pkg_exec("version -t '{$v1}' '{$v2}'", $stdout, $stderr);

	if ($rc != 0) {
		return '?';
	}

	return str_replace("\n", "", $stdout);
}

/* Check if package is installed */
function is_pkg_installed($pkg_name) {
	global $g;

	if (empty($pkg_name)) {
		return false;
	}

	return pkg_call("info -e " . $pkg_name, true);
}

/* Install package, $pkg_name should not contain prefix */
function pkg_install($pkg_name, $force = false) {
	global $g;
	$result = false;

	$shortname = $pkg_name;
	pkg_remove_prefix($shortname);

	$pkg_force = "";
	if ($force) {
		$pkg_force = "-f ";
	}

	pkg_debug("Installing package {$shortname}\n");
	if ($force || !is_pkg_installed($pkg_name)) {
		$result = pkg_call("install -y " . $pkg_force . $pkg_name);
		/* Cleanup cache to free disk space */
		pkg_call("clean -y");
	}

	return $result;
}

/* Delete package from FreeBSD, $pkg_name should not contain prefix */
function pkg_delete($pkg_name) {
	global $g;

	$shortname = $pkg_name;
	pkg_remove_prefix($shortname);

	pkg_debug("Removing package {$shortname}\n");
	if (is_pkg_installed($pkg_name)) {
		pkg_call("delete -y " . $pkg_name);
		/* Cleanup unnecessary dependencies */
		pkg_call("autoremove -y");
	}
}

/* Check if package is present in config.xml */
function is_package_installed($package_name) {
	return (get_package_id($package_name) != -1);
}

/* Find package array index */
function get_package_id($package_name) {
	foreach (config_get_path('installedpackages/package', []) as $idx => $pkg) {
		if ($pkg['name'] == $package_name ||
		    get_package_internal_name($pkg) == $package_name) {
			return $idx;
		}
	}

	return -1;
}

/* Return internal_name when it's defined, otherwise, returns name */
function get_package_internal_name($package_data) {
	if (isset($package_data['internal_name']) &&
	    ($package_data['internal_name'] != "")) {
		/* e.g. name is Ipguard-dev, internal name is ipguard */
		return $package_data['internal_name'];
	} else {
		return $package_data['name'];
	}
}

function pkg_parse_json_output($raw) {
	// New format: one JSON array object
	$decoded = json_decode($raw, true);
	if (is_array($decoded) && array_is_list($decoded)) {
		return $decoded;
	}

	// Old format: one JSON object per line (NDJSON)
	return array_filter(array_map(
		fn($line) => json_decode($line, true),
		explode("\n", chop($raw))
	));
}

// Get information about packages.
function get_pkg_info($pkgs = 'all', $remote_repo_usage_disabled = false,
    $installed_pkgs_only = false) {
	global $g, $input_errors;

	$out = $err = $extra_param = '';
	$rc = 0;

	unset($pkg_filter);

	if (is_array($pkgs)) {
		$pkg_filter = $pkgs;
		$pkgs = g_get('pkg_prefix') . '*';
	} elseif ($pkgs == 'all') {
		$pkgs = g_get('pkg_prefix') . '*';
	}

	$base_packages = (substr($pkgs, 0, strlen(g_get('pkg_prefix'))) !=
	    g_get('pkg_prefix'));

	if ($installed_pkgs_only && !is_pkg_installed($pkgs)) {
		/*
		 * Return early if the caller wants just installed packages
		 * and there are none.  Saves doing any calls that might
		 * access a remote package repo.
		 */
		return array();
	}

	if (!function_exists('is_subsystem_dirty')) {
		require_once("util.inc");
	}

	/* Do not run remote operations if pkg has a lock */
	if (is_subsystem_dirty('pkg')) {
		$remote_repo_usage_disabled = true;
		$lock = false;
	} else {
		$lock = true;
	}

	if ($lock) {
		mark_subsystem_dirty('pkg');
	}

	if ($remote_repo_usage_disabled) {
		$extra_param = "-U ";
	}

	$did_search = false;
	$search_rc = 0;
	$info_rc = 0;
	$search_items = array();
	$info_items = array();

	if ($base_packages) {
		$repo_param = "";
	} else {
		$repo_param = "-r {$g['product_name']}";
	}

	/*
	 * If we want more than just the currently installed packages or
	 * we want up-to-date remote repo info then do a full pkg search
	 */
	if (!$installed_pkgs_only || !$remote_repo_usage_disabled) {
		$did_search = true;
		/* Update the repository access credentials. */
		mwexec("/usr/local/sbin/{$g['product_name']}-repo-setup");
		$search_rc = pkg_exec("search {$repo_param} " .
		    "{$extra_param}-R --raw-format json-compact " .
		    $pkgs, $search_out, $search_err);
		if ($search_rc == 0) {
			$search_items = pkg_parse_json_output($search_out);
		}
	}

	/*
	 * We always should look for local items to detect packages that
	 * were removed from remote repo but are already installed locally
	 *
	 * Take pkg search return code into consideration to fallback to local
	 * information when remote repo is not accessible
	 */
	if (is_pkg_installed($pkgs) || $search_rc != 0) {
		$info_rc = pkg_exec("info -R --raw-format json-compact " .
		    $pkgs, $info_out, $info_err);
		if ($info_rc == 0) {
			$info_items = pkg_parse_json_output($info_out);
		}
	}

	if ($lock) {
		clear_subsystem_dirty('pkg');
	}

	if ($search_rc != 0 && $info_rc != 0) {
		update_status("\n" . gettext(
		    "ERROR: Error trying to get packages list. Aborting...")
		    . "\n");
		update_status($search_err . "\n" . $info_err);
		$input_errors[] = gettext(
		    "ERROR: Error trying to get packages list. Aborting...") .
		    "\n";
		$input_errors[] = $search_err . "\n" . $info_err;
		return array();
	}

	/* It was not possible to search, use local information only */
	if ($search_rc != 0 || !$did_search) {
		$search_items = $info_items;
	} else {
		foreach ($info_items as $pkg_info) {
			if (empty($pkg_info['name'])) {
				continue;
			}

			if (array_search($pkg_info['name'], array_column(
			    $search_items, 'name')) === FALSE) {
				$pkg_info['obsolete'] = true;
				$search_items[] = $pkg_info;
			}
		}
	}

	$result = array();
	foreach ($search_items as $pkg_info) {
		if (empty($pkg_info['name'])) {
			continue;
		}

		if (isset($pkg_filter) && !in_array($pkg_info['name'],
		    $pkg_filter)) {
			continue;
		}

		$pkg_info['shortname'] = $pkg_info['name'];
		pkg_remove_prefix($pkg_info['shortname']);

		/* XXX: Add it to globals.inc? */
		$pkg_info['changeloglink'] =
		    "https://github.com/pfsense/FreeBSD-ports/commits/devel/" .
		    $pkg_info['categories'][0] . '/' . $pkg_info['name'];

		$pkg_is_installed = false;

		if (is_pkg_installed($pkg_info['name'])) {
			$rc = pkg_exec("query %R {$pkg_info['name']}", $out,
			    $err);
			if (!$base_packages &&
			    rtrim($out) != g_get('product_name')) {
				continue;
			}

			$pkg_info['installed'] = true;
			$pkg_is_installed = true;

			$rc = pkg_exec("query %v {$pkg_info['name']}", $out,
			    $err);

			if ($rc != 0) {
				update_status("\n" . gettext("ERROR: Error " .
				    "trying to get package version. " .
				    "Aborting...") . "\n");
				update_status($err);
				$input_errors[] = gettext("ERROR: Error " .
				    "trying to get package version. " .
				    "Aborting...") . "\n";
				$input_errors[] = $err;
				return array();
			}

			$pkg_info['installed_version'] = str_replace("\n", "",
			    $out);

			/*
			 * We used pkg info to collect pkg data so remote
			 * version is not available. Lets try to collect it
			 * using rquery if possible
			 */
			if ($search_rc != 0 || !$did_search) {
				$rc = pkg_exec(
				    "rquery -U %v {$pkg_info['name']}", $out,
				    $err);

				if ($rc == 0) {
					/*
					 * just consider the first line of output from rquery
					 * ref: https://github.com/freebsd/pkg/issues/2164
					 */
					$pkg_info['version'] = explode("\n", $out)[0];
				}
			}

		} else if (is_package_installed($pkg_info['shortname'])) {
			$pkg_info['broken'] = true;
			$pkg_is_installed = true;
		}

		$pkg_info['desc'] = preg_replace('/\n+WWW:.*$/', '',
		    $pkg_info['desc']);

		if (!$installed_pkgs_only || $pkg_is_installed) {
			$result[] = $pkg_info;
		}
		unset($pkg_info);
	}

	/* Sort result alphabetically */
	usort($result, function($a, $b) {
		return(strcasecmp ($a['name'], $b['name']));
	});

	return $result;
}

/*
 * If binary pkg is installed but post-install tasks were not
 * executed yet, do it now.
 * This scenario can happen when a pkg is pre-installed during
 * build phase, and at this point, cannot find a running system
 * to register itself in config.xml and also execute custom
 * install functions
 */
function register_all_installed_packages(bool $force = false) {
	$pkg_info = get_pkg_info('all', true, true);

	foreach ($pkg_info as $pkg) {
		pkg_remove_prefix($pkg['name']);

		if (!$force && is_package_installed($pkg['name'])) {
			continue;
		}

		update_status(sprintf(gettext(
		    "Running last steps of %s installation.") . "\n",
		    $pkg['name']));
		install_package_xml($pkg['name']);
	}
}

/*
 * resync_all_package_configs() Force packages to setup their configuration
 * and rc.d files.  This function may also print output to the terminal
 * indicating progress.
 */
function resync_all_package_configs($show_message = false) {
	logger(LOG_INFO, localize_text("Resyncing configuration for all packages."));

	if ($show_message == true) {
		echo "Syncing packages:";
	}

	foreach (config_get_path('installedpackages/package', []) as $idx => $package) {
		if (empty($package['name'])) {
			continue;
		}
		if ($show_message == true) {
			echo " " . $package['name'];
		}
		if (!is_platform_booting()) {
			stop_service(get_package_internal_name($package));
		}
		sync_package($package['name']);
		update_status(gettext("Syncing packages...") . "\n");
	}

	if ($show_message == true) {
		echo " done.\n";
	}
}

function uninstall_package($package_name) {
	global $g;

	$internal_name = $package_name;
	$id = get_package_id($package_name);
	if ($id >= 0) {
		$internal_name = get_package_internal_name(
		    config_get_path("installedpackages/package/{$id}"));
		stop_service($internal_name);
	}
	$pkg_name = g_get('pkg_prefix') . $internal_name;

	if (is_pkg_installed($pkg_name)) {
		update_status(gettext("Removing package...") . "\n");
		pkg_delete($pkg_name);
	} else {
		delete_package_xml($package_name);
	}

	update_status(gettext("done.") . "\n");
}

function reinstall_package($package_name) {
	global $g;

	$internal_name = $package_name;
	$id = get_package_id($package_name);
	if ($id >= 0) {
		$internal_name = get_package_internal_name(
			config_get_path("installedpackages/package/{$id}"));
	}
	$pkg_name = g_get('pkg_prefix') . $internal_name;
	pkg_install($pkg_name);
}

/* Run <custom_php_resync_config_command> */
function sync_package($package_name) {
	global $builder_package_install;

	// If this code is being called by pfspkg_installer
	// which the builder system uses then return (ignore).
	if ($builder_package_install) {
		return;
	}

	if (empty(config_get_path('installedpackages/package', []))) {
		return;
	}

	if (($pkg_id = get_package_id($package_name)) == -1) {
		// This package doesn't really exist - exit the function.
		return;
	}

	$package = config_get_path("installedpackages/package/{$pkg_id}");
	if (empty($package)) {
		// No package belongs to the pkg_id passed to this function.
		return;
	}

	if (!file_exists("/usr/local/pkg/" . $package['configurationfile'])) {
		logger(LOG_WARNING, localize_text("The %s package is missing its " .
		    "configuration file and must be reinstalled.",
		    $package['name']));
		delete_package_xml($package['name']);
		return;
	}

	$pkg_config = parse_xml_config_pkg("/usr/local/pkg/" .
	    $package['configurationfile'], "packagegui");
	if (isset($pkg_config['nosync'])) {
		return;
	}

	/* Bring in package include files */
	if (!empty($pkg_config['include_file'])) {
		$include_file = $pkg_config['include_file'];
		if (file_exists($include_file)) {
			require_once($include_file);
		} else {
			logger(LOG_WARNING, localize_text('Reinstalling package %1$s " .
			    "because its include file(%2$s) is missing!',
			    $package['name'], $include_file));
			uninstall_package($package['name']);
			if (reinstall_package($package['name']) != 0) {
				logger(LOG_ERR, localize_text("Reinstalling " .
				    "package %s failed. Take appropriate " .
				    "measures!!!", $package['name']));
				return;
			}
			if (file_exists($include_file)) {
				require_once($include_file);
			} else {
				return;
			}
		}
	}

	if (!empty($pkg_config['custom_php_global_functions'])) {
		eval($pkg_config['custom_php_global_functions']);
	}
	if (!empty($pkg_config['custom_php_resync_config_command'])) {
		eval($pkg_config['custom_php_resync_config_command']);
	}
}

/* Read info.xml installed by package and return an array */
function read_package_config($package_name) {
	global $g;

	$pkg_info_xml = '/usr/local/share/' . g_get('pkg_prefix') . $package_name .
	    '/info.xml';

	if (!file_exists($pkg_info_xml)) {
		return false;
	}

	$pkg_info = parse_xml_config_pkg($pkg_info_xml, 'pfsensepkgs');

	if (empty($pkg_info)) {
		return false;
	}

	/* it always returns an array with 1 item */
	return $pkg_info['package'][0];
}

/* Read package configurationfile and return an array */
function read_package_configurationfile($package_name) {
	$pkg_config = array();
	$id = get_package_id($package_name);
	$pkg_data = config_get_path("installedpackages/package/{$id}", []);

	if ($id < 0 || empty($pkg_data)) {
		return $pkg_config;
	}

	if (empty($pkg_data['configurationfile'])) {
		return $pkg_config;
	}

	if (!file_exists('/usr/local/pkg/' . $pkg_data['configurationfile'])) {
		return $pkg_config;
	}

	$pkg_config = parse_xml_config_pkg('/usr/local/pkg/' .
	    $pkg_data['configurationfile'], "packagegui");

	return $pkg_config;
}

function get_after_install_info($package_name) {
	$pkg_config = read_package_config($package_name);

	if (isset($pkg_config['after_install_info'])) {
		return $pkg_config['after_install_info'];
	}

	return '';
}

function eval_once($toeval) {
	global $evaled;
	if (!$evaled) {
		$evaled = array();
	}
	$evalmd5 = md5($toeval);
	if (!in_array($evalmd5, $evaled)) {
		@eval($toeval);
		$evaled[] = $evalmd5;
	}
	return;
}

function install_package_xml($package_name) {
	if (($pkg_info = read_package_config($package_name)) == false) {
		return false;
	}

	pkg_debug(gettext("Beginning package installation.") . "\n");
	logger(LOG_INFO, localize_text('Beginning package installation for %s .',
	    $pkg_info['name']));

	/* add package information to config.xml */
	$pkgid = get_package_id($pkg_info['name']);
	update_status(gettext("Saving updated package information...") . "\n");
	if ($pkgid == -1) {
		$changedesc = sprintf(gettext("Installed %s package."),
		    $pkg_info['name']);
		$to_output = gettext("done.") . "\n";
		config_set_path('installedpackages/package/', $pkg_info);
	} else {
		$pkgs[$pkgid] = $pkg_info;
		$changedesc = sprintf(gettext("Overwrote previous " .
		    "installation of %s."), $pkg_info['name']);
		$to_output = gettext("overwrite!") . "\n";
		config_set_path("installedpackages/package/{$pkgid}", $pkg_info);
	}
	write_config(sprintf(gettext("Intermediate config write during " .
	    "package install for %s."), $pkg_info['name']), false, true);
	update_status($to_output);

	if (($pkgid = get_package_id($package_name)) == -1) {
		update_status(sprintf(gettext('The %1$s package is not ' .
		    'installed.%2$sInstallation aborted.'), $package_name,
		    "\n\n"));

		uninstall_package($package_name);
		write_config($changedesc, false, true);
		logger(LOG_ERR, localize_text("Failed to install package: %s.",
		    $pkg_info['name']));
		update_status(gettext("Failed to install package.") . "\n");
		return false;
	}

	if (!file_exists("/usr/local/pkg/" . $pkg_info['configurationfile'])) {
		pkg_debug("Unable to find config file\n");
		update_status(gettext("Loading package configuration... " .
		    "failed!") .  "\n\n" . gettext("Installation aborted."));
		pkg_debug(gettext("Unable to load package configuration. " .
		    "Installation aborted.") ."\n");

		uninstall_package($package_name);
		write_config($changedesc, false, true);
		logger(LOG_ERR, localize_text("Failed to install package: %s.",
		    $pkg_info['name']));
		update_status(gettext("Failed to install package.") . "\n");
		return false;
	}

	update_status(gettext("Loading package configuration... "));
	$pkg_config = parse_xml_config_pkg("/usr/local/pkg/" .
	    $pkg_info['configurationfile'], "packagegui");
	update_status(gettext("done.") . "\n");
	update_status(gettext("Configuring package components...") .
	    "\n");
	if (!empty($pkg_config['filter_rules_needed'])) {
		config_set_path("installedpackages/package/{$pkgid}/filter_rule_function",
						$pkg_config['filter_rules_needed']);
	}
	/* modify system files */

	/* if a require exists, include it.  this will
	 * show us where an error exists in a package
	 * instead of making us blindly guess
	 */
	$missing_include = false;
	if ($pkg_config['include_file'] <> "") {
		update_status(gettext("Loading package instructions...") .
		    "\n");
		if (file_exists($pkg_config['include_file'])) {
			pkg_debug("require_once('" .
			    $pkg_config['include_file'] . "')\n");
			require_once($pkg_config['include_file']);
		} else {
			pkg_debug("Missing include " .
			    "{$pkg_config['include_file']}\n");
			$missing_include = true;
			update_status(sprintf(gettext("Include %s is missing!"),
			    basename($pkg_config['include_file'])) . "\n");

			uninstall_package($package_name);
			write_config($changedesc, false, true);
			logger(LOG_ERR, localize_text(
			    "Failed to install package: %s.",
			    $pkg_info['name']));
			update_status(gettext("Failed to install package.") .
			    "\n");
			return false;
		}
	}

	/* custom commands */
	update_status(gettext("Custom commands...") . "\n");
	if ($missing_include == false) {
		if ($pkg_config['custom_php_global_functions'] <> "") {
			update_status(gettext(
			    "Executing custom_php_global_functions()..."));
			eval_once($pkg_config['custom_php_global_functions']);
			update_status(gettext("done.") . "\n");
		}
		if ($pkg_config['custom_php_install_command']) {
			update_status(gettext(
			    "Executing custom_php_install_command()..."));
			eval_once($pkg_config['custom_php_install_command']);
			update_status(gettext("done.") . "\n");
		}
		if ($pkg_config['custom_php_resync_config_command'] <> "") {
			update_status(gettext(
			    "Executing custom_php_resync_config_command()..."));
			eval_once(
			    $pkg_config['custom_php_resync_config_command']);
			update_status(gettext("done.") . "\n");
		}
	}
	/* sidebar items */
	if (is_array($pkg_config['menu'])) {
		$menus = config_get_path('installedpackages/menu', []);
		update_status(gettext("Menu items... "));
		foreach ($pkg_config['menu'] as $menu) {
			foreach ($menus as $amenu) {
				if ((trim($amenu['name']) == trim($menu['name'])) &&
				    ($amenu['section'] == $menu['section'])) {
					continue 2;
				}
			}
			$menus[] = $menu;
		}
		config_set_path('installedpackages/menu', $menus);
		update_status(gettext("done.") . "\n");
	}
	/* services */
	if (is_array($pkg_config['service'])) {
		update_status(gettext("Services... "));
		$services = config_get_path('installedpackages/service', []);
		foreach ($pkg_config['service'] as $service) {
			if (empty($service)) {
				continue;
			}
			foreach ($services as $aservice) {
				if (empty($aservice)) {
					continue;
				}
				if (trim($aservice['name']) == trim($service['name'])) {
					continue 2;
				}
			}
			$services[] = $service;
		}
		config_set_path('installedpackages/service', $services);
		update_status(gettext("done.") . "\n");
	}
	if (is_array($pkg_config['tabs'])) {
		config_set_path("installedpackages/package/{$pkgid}/tabs",$pkg_config['tabs']);
	}
	/* plugins */
	if (isset($pkg_config['include_file'])) {
		config_set_path("installedpackages/package/{$pkgid}/include_file", $pkg_config['include_file']);
	}
	if (is_array($pkg_config['plugins'])) {
		config_set_path("installedpackages/package/{$pkgid}/plugins", $pkg_config['plugins']);
	}
	if (!empty($pkg_config['ramdisk_dir_names']) && is_string($pkg_config['ramdisk_dir_names'])) {
		config_set_path("installedpackages/package/{$pkgid}/ramdisk_dir_names", $pkg_config['ramdisk_dir_names']);
	}

	update_status(gettext("Writing configuration... "));
	write_config($changedesc);
	logger(LOG_INFO, localize_text("Successfully installed package: %s.",
	    $pkg_info['name']));
	update_status(gettext("done.") . "\n");
	if ($pkg_info['after_install_info']) {
		update_status($pkg_info['after_install_info']);
	}

	/* set up package logging streams */
	if ($pkg_info['logging']) {
		system_syslogd_start(true);
	}

	pkg_start_services_stopped_for_upgrade($package_name);

	return true;
}

/*
 * File listing the services of a package which were running when the
 * package was deinstalled as part of an upgrade or reinstall.
 */
function pkg_upgrade_services_file($package_name) {
	return g_get('tmp_path') . "/pkg_upgrade_services." .
	    basename($package_name);
}

/*
 * Start the services which delete_package_xml() stopped during the
 * deinstall step of an upgrade or reinstall, unless the package started
 * them itself while syncing its configuration.
 */
function pkg_start_services_stopped_for_upgrade($package_name) {
	$services_file = pkg_upgrade_services_file($package_name);
	if (!file_exists($services_file)) {
		return;
	}

	$services = file($services_file, FILE_IGNORE_NEW_LINES |
	    FILE_SKIP_EMPTY_LINES);
	unlink_if_exists($services_file);
	if (!is_array($services)) {
		return;
	}

	foreach ($services as $service) {
		if (is_service_running($service)) {
			continue;
		}
		update_status(sprintf(gettext("Starting service %s..."),
		    $service));
		logger(LOG_NOTICE, localize_text(
		    "Starting service %s which was running before the package was upgraded.",
		    $service));
		start_service($service);
		update_status(gettext("done.") . "\n");
	}
}

function delete_package_xml($package_name, $when = "post-deinstall") {
	global $g;


	$pkgid = get_package_id($package_name);
	if ($pkgid == -1) {
		update_status(sprintf(gettext('The %1$s package is not ' .
		    'installed.%2$sDeletion aborted.'), $package_name, "\n\n"));
		ob_flush();
		sleep(1);
		return;
	}
	pkg_debug(sprintf(gettext("Removing %s package... "), $package_name));
	update_status(sprintf(gettext("Removing %s components..."),
	    $package_name) . "\n");
	/* parse package configuration */
	$pkg_info = config_get_path("installedpackages/package/{$pkgid}",[]);
	$services = config_get_path('installedpackages/service', []);
	if (file_exists("/usr/local/pkg/" . $pkg_info['configurationfile'])) {
		$pkg_config = parse_xml_config_pkg("/usr/local/pkg/" .
		    $pkg_info['configurationfile'], "packagegui");
		/* remove menu items */
		if (is_array($pkg_config['menu'])) {
			$menus = config_get_path('installedpackages/menu', []);
			update_status(gettext("Menu items... "));
			foreach ($pkg_config['menu'] as $menu) {
				foreach ($menus as $key => $amenu) {
					if ((trim($amenu['name']) == trim($menu['name'])) &&
					    ($amenu['section'] == $menu['section'])) {
						unset($menus[$key]);
						break;
					}
				}
			}
			config_set_path('installedpackages/menu', $menus);
			update_status(gettext("done.") . "\n");
		}
		/* remove services */
		if (is_array($pkg_config['service']) && is_array($services)) {
			update_status(gettext("Services... "));
			$running_services = array();
			foreach ($pkg_config['service'] as $service) {
				if (empty($service)) {
					continue;
				}
				foreach ($services as $key => $instservice) {
					if (empty($instservice) ||
					    ($instservice['name'] !=
					    $service['name'])) {
						continue;
					}
					if (!is_platform_booting()) {
						/*
						 * Remember running services so
						 * install_package_xml() can start them
						 * again if this is an upgrade.
						 */
						if (($when == "deinstall") &&
						    is_service_running($service['name'])) {
							$running_services[] =
							    $service['name'];
						}
						stop_service($service['name']);
					}
					if ($service['rcfile']) {
						if (empty($service['prefix'])) {
							$prefix = RCFILEPREFIX;
						} else {
							$prefix =
							    $service['prefix'];
						}
						unlink_if_exists($prefix .
						    $service['rcfile']);
					}
					config_del_path("installedpackages/service/{$key}");
				}
			}
			if (!empty($running_services)) {
				file_put_contents(
				    pkg_upgrade_services_file($package_name),
				    implode("\n", $running_services) . "\n");
			}
			update_status(gettext("done.") . "\n");
		}
		/*
		 * XXX: Otherwise inclusion of config.inc again invalidates
		 *      actions taken.
		 *	Same is done during installation.
		 */
		write_config(sprintf(gettext("Intermediate config write " .
		    "during package removal for %s."), $package_name), false, true);

		/*
		 * If a require exists, include it. this will
		 * show us where an error exists in a package
		 * instead of making us blindly guess
		 */
		$missing_include = false;
		if ($pkg_config['include_file'] <> "") {
			update_status(gettext("Loading package instructions...")
			    . "\n");
			if (file_exists($pkg_config['include_file'])) {
				pkg_debug("require_once(\"" .
				    "{$pkg_config['include_file']}\")\n");
				require_once($pkg_config['include_file']);
			} else {
				pkg_debug("Missing include " .
				    $pkg_config['include_file'] . "\n");
				$missing_include = true;
				update_status(sprintf(gettext("Include file " .
				    "%s could not be found for inclusion."),
				    basename($pkg_config['include_file'])) .
				    "\n");
			}
		}
		/*
		 * NOTE: It is not possible to handle parse errors on eval.
		 * So we prevent it from being run at all to not interrupt all
		 * the other code.
		 */
		if ($when == "deinstall" && $missing_include == false) {
			/*
			 * evaluate this package's global functions and pre
			 * deinstall commands
			 */
			if ($pkg_config['custom_php_global_functions'] <> "") {
				eval_once($pkg_config['custom_php_global_functions']);
			}
			if ($pkg_config['custom_php_pre_deinstall_command'] <> "") {
				eval_once($pkg_config['custom_php_pre_deinstall_command']);
			}
		}
		/* deinstall commands */
		if ($when == "deinstall" &&
		    $pkg_config['custom_php_deinstall_command'] <> "") {
			update_status(gettext("Deinstall commands... "));
			if ($missing_include == false) {
				eval_once($pkg_config['custom_php_deinstall_command']);
				update_status(gettext("done.") . "\n");
			} else {
				update_status("\n". gettext("Not executing " .
				    "custom deinstall hook because an " .
				    "include is missing.") . "\n");
			}
		}
	}
	/* syslog */
	$need_syslog_restart = false;
	if (is_array($pkg_info['logging']) && !empty($pkg_info['logging']['logfilename'])) {
		update_status(gettext("Syslog entries... "));
		/* remove package-related syslog configuration but retain log data,
		 * see https://redmine.pfsense.org/issues/11846 */
		@unlink_if_exists("{$g['varetc_path']}/syslog.d/" . basename($pkg_info['logging']['logfilename']) . ".conf");
		update_status("done.\n");
		$need_syslog_restart = true;
	}

	if ($when == "post-deinstall") {
		/* the package is being removed, not upgraded */
		unlink_if_exists(pkg_upgrade_services_file($package_name));

		/* remove config.xml entries */
		update_status(gettext("Configuration... "));
		config_del_path("installedpackages/package/{$pkgid}");
		update_status(gettext("done.") . "\n");
		write_config(sprintf(gettext("Removed %s package."),
		    $package_name));
		/*
		 * remove package entry from /etc/syslog.conf if needed
		 * this must be done after removing the entries from config.xml
		 */
		if ($need_syslog_restart) {
			system_syslogd_start(true);
		}
	}
}

/*
 * Used during upgrade process or restore backup process, verify all
 * packages installed in config.xml and install pkg accordingly
 */
function package_reinstall_all() {
	global $g;

	$pkgs = config_get_path('installedpackages/package');
	if ($pkgs === null) {
		return true;
	}

	/*
	 * Configure default pkg repo for current version instead of
	 * using it from backup, that could be older
	 */
	$default_repo = pkg_get_default_repo();
	$current_repo_path = "";
	if (!empty(config_get_path('system/pkg_repo_conf_path'))) {
		$current_repo_path = config_get_path('system/pkg_repo_conf_path');
	}

	if (($current_repo_path != $default_repo['path']) && ($current_repo_path != $default_repo['name'])) {
		config_set_path('system/pkg_repo_conf_path', $default_repo['name']);
		write_config( "Configured default pkg repo after restore");
		pkg_switch_repo();
	}

	/* wait for internet connection */
	logger(LOG_NOTICE, localize_text("Waiting for Internet connection to update pkg " .
	    "metadata and finish package reinstallation"));
	$ntries = 3;
	while ($ntries > 0) {
		if (pkg_update(true)) {
			break;
		}
		sleep(1);
		$ntries--;
	}

	if ($ntries == 0) {
		return false;
	}

	if (!empty($pkgs)) {
		$pkg_info = get_pkg_info();
	}

	foreach ($pkgs as $package) {
		$found = false;
		foreach ($pkg_info as $pkg) {
			pkg_remove_prefix($pkg['name']);
			if ($pkg['name'] == $package['internal_name']) {
				pkg_install(g_get('pkg_prefix') . $package['internal_name'], true);
				$found = true;
			} elseif ($pkg['name'] == $package['name']) {
				/* some packages use 'name' as the package name,
				 * see https://redmine.pfsense.org/issues/12766 */
				pkg_install(g_get('pkg_prefix') . $package['name'], true);
				$found = true;
			}
			if ($found) {
				break;
			}
		}

		if (!$found) {
			if (!function_exists("file_notice")) {
				require_once("notices.inc");
			}

			/* Name of the package that cannot be found. If it has
			 * an internal name, include that as well. */
			$pkgname = $package['name'];
			if (!empty($package['internal_name'])) {
				$pkgname .= " ({$package['internal_name']})";
			}
			file_notice(gettext("Package reinstall"),
			    sprintf(gettext("Package %s does not exist in " .
			    "current %s version and it has been removed."),
			    $pkgname, g_get('product_label')));
			uninstall_package($package);
		}
	}

	/*
	 * Verify remaining binary packages not present in current config
	 * during backup restore and remove them
	 */
	$installed_packages = get_pkg_info('all', true, true);
	foreach ($installed_packages as $package) {
		$shortname = $package['name'];
		pkg_remove_prefix($shortname);
		if (get_package_id($shortname) != -1) {
			continue;
		}
		pkg_delete($package['name']);
	}

	return true;
}

function stop_packages() {
	require_once("config.inc");
	require_once("functions.inc");
	require_once("filter.inc");
	require_once("shaper.inc");
	require_once("captiveportal.inc");
	require_once("pkg-utils.inc");
	require_once("pfsense-utils.inc");
	require_once("service-utils.inc");

	logger(LOG_INFO, localize_text("Stopping all packages."));

	$rcfiles = glob(RCFILEPREFIX . "*.sh");
	if (!$rcfiles) {
		$rcfiles = array();
	} else {
		$rcfiles = array_flip($rcfiles);
		if (!$rcfiles) {
			$rcfiles = array();
		}
	}

	foreach (config_get_path('installedpackages/package', []) as $package) {
		$internal_name = get_package_internal_name($package);
		if (is_service_running($internal_name)) {
			echo " Stopping package {$package['name']}...";
			stop_service($internal_name);
			echo "done.\n";
			unset($rcfiles[RCFILEPREFIX . strtolower($internal_name) . ".sh"]);
		}
	}

	foreach ($rcfiles as $rcfile => $number) {
		$shell = @popen("/bin/sh", "w");
		if ($shell) {
			echo " Stopping {$rcfile}...";
			if (!@fwrite($shell,
			    "{$rcfile} stop >>/tmp/bootup_messages 2>&1")) {
				if ($shell) {
					pclose($shell);
				}
				$shell = @popen("/bin/sh", "w");
			}
			echo "done.\n";
			pclose($shell);
		}
	}
}

/* Identify which meta package is installed */
function get_meta_pkg_name() {
	$product_name = g_get('product_name');
	foreach (g_get('alternativemetaports') as $suffix) {
		if (is_pkg_installed("{$product_name}-{$suffix}")) {
			return "{$product_name}-{$suffix}";
		}
	}
	if (is_pkg_installed($product_name)) {
		return $product_name;
	}
	return false;
}

function get_core_pkg_names() {
	$product_name = g_get('product_name');

	// This query mirrors pfSense-upgrade logic.
	$rc = pkg_exec("query -e \"%n ~ {$product_name}-kernel-* || %n ~ {$product_name}-base*\" %n", $stdout, $stderr);
	if ($rc != 0) {
		return false;
	}
	// Clean up the output.
	$stdout = implode(' ', array_filter(explode(PHP_EOL, $stdout)));

	return $stdout;
}

/* Identify which package has the product dependencies */
function get_dep_pkg_name() {
	$name = get_meta_pkg_name();

	if ($name == false) {
		return false;
	}

	// The dependencies have been moved to another package.
	if ($name == g_get('product_name')) {
		$name .= '-system';
	}

	return $name;
}

/* Identify which base package is installed */
function get_base_pkg_name() {
	global $g;

	/* XXX: Use pkg annotation */
	if (is_pkg_installed(g_get('product_name') . '-base-' . g_get('product_name'))) {
		return g_get('product_name') . '-base-' . g_get('product_name');
	} else if (is_pkg_installed(g_get('product_name') . '-base')) {
		return g_get('product_name') . '-base';
	}
	return false;
}

/* Verify if system needs updating from selected repo or upgrading from available repos (meta package or base) */
function get_system_pkg_version($use_cache = true, $updates_only = true) {
	$result = ['pkg_use_cache' => $use_cache];

	if (!get_dnsavailable()) {
		$result['pkg_version_error'] = "DNS servers not available";
		return $result;
	}

	// Check the cache; pfSense-upgrade returns 2 when there's a new version.
	$cache_file = g_get('version_cache_file');
	$rc_file = $cache_file . '.rc';
	$product_name = g_get('product_name');
	$rc = "";
	if ($use_cache && file_exists($rc_file) &&
	    (time()-filemtime($rc_file) < g_get('version_cache_refresh'))) {
		$rc = chop(@file_get_contents($rc_file));
	}

	if ($rc == "2") {
		// A new version was previously detected, no need to check again.
		$output = @file_get_contents($cache_file);
	} else if ($rc != "0") {
		// Check for new versions and update the cache.
		// "-c" (updates) checks active repo
		// "-C" (upgrades) checks alternative repos.
		$output = exec(
			"/usr/local/sbin/{$product_name}-upgrade ".
		    ($updates_only?'-c':'-C'),
			$_gc, $rc
		);
		if (($rc != 0) && ($rc != 2)) {
			if ($rc == 75) {
				$result['pkg_busy'] = "1";
			}
			$result['pkg_version_error'] = "{$product_name}-upgrade error: {$rc}";
			return $result;
		}

		// Update the cache on success.
		@file_put_contents($cache_file, $output);
		@file_put_contents($rc_file, $rc);
	}
	if (strval($rc) == "2") {
		// Get the new version.
		$new_version = explode(' ', $output)[0];
	}

	$installed_packages = '';
	if (isset($new_version)) {
		// Check additional packages to mirror pfSense-upgrade's logic.
		$installed_packages = implode(' ', array_filter([
			get_core_pkg_names() ?: '',
			get_meta_pkg_name() ?: ''
		]));
	} else {
		// No need to check additional packages, just get the meta package version.
		$installed_packages = get_meta_pkg_name();
	}
	if (empty($installed_packages)) {
		$result['pkg_version_error'] = "no meta or core packages found";
		return $result;
	}

	// Get the greatest version between packages.
	$installed_version = null;
	foreach (get_pkg_info($installed_packages, true, true) as $item) {
		if (!isset($item['installed_version'])) {
			continue;
		} elseif (!isset($installed_version)) {
			$installed_version = $item['installed_version'];
		}
		$installed_version = match (pkg_version_compare($installed_version, $item['installed_version'])) {
			'<' => $item['installed_version'],
			default => $installed_version,
		};
	}
	if (!isset($installed_version)) {
		$result['pkg_version_error'] = "could not determine system version";
		return $result;
	}

	// Only return version info on success.
	$result = [
		'version' => $new_version ?: $installed_version,
		'installed_version' => $installed_version,
	];
	$result['pkg_version_compare'] = pkg_version_compare($result['installed_version'], $result['version']);

	return $result;
}

/* List available repos */
function pkg_list_repos() {
	global $g;

	$repo_base = "{$g['pkg_repos_path']}/{$g['product_name']}-repo";
	$result = array();
	$name_files = glob("{$repo_base}-*.name");
	foreach ($name_files as $name_file) {
		$repo_name = file_get_contents($name_file);
		if ($repo_name == false || strlen($repo_name) <= 1) {
			continue;
		}
		$old = 0;
		$new = 0;
		$repo_name_base = "{$repo_base}-{$repo_name}";
		if (file_exists("{$repo_name_base}.conf")) {
			$old = 1;
		} else {
			if (sscanf($name_file,
			    "{$repo_base}-%x.name", $repo_id) != 1) {
				continue;
			}
			if ($repo_id < 0 || $repo_id > 0xffff) {
				continue;
			}
			$repo_name_base = sprintf("%s-%04x",
			    $repo_base, $repo_id);
			if (file_exists("{$repo_name_base}.conf")) {
				$new = 1;
			}
		}
		if ($old == 0 && $new == 0) {
			continue;
		}
		$descr_file = "{$repo_name_base}.descr";
		if (file_exists($descr_file)) {
			$descr = file_get_contents($descr_file);
			if ($descr == false) {
				$descr = 'Unknown';
			}
		} else {
			$descr = 'Unknown';
		}
		$entry = array(
		    'name' => $repo_name,
		    'path' => "{$repo_name_base}.conf",
		    'descr' => $descr
		);
		if ($new == 1) {
			$entry['id'] = $repo_id;
		}
		if (file_exists("{$repo_name_base}.default")) {
			$entry['default'] = true;
		}
		$result[] = $entry;
	}

	return $result;
}

function pkg_get_default_repo() {
	$repos = pkg_list_repos();

	foreach ($repos as $repo) {
		if (isset($repo['default'])) {
			return $repo;
		}
	}

	/* No default found, return the first one */
	return ($repos[0]);
}

/* List available repos on a format to be used by selectors */
function pkg_build_repo_list() {
	$repos = pkg_list_repos();
	$list = array();

	foreach ($repos as $repo) {
		$list[$repo['name']] = $repo['descr'];
	}

	return($list);
}

/* Find repo by path */
function pkg_get_repo_name($path) {
	$repos = pkg_list_repos();

	$default = $repos[0]['name'];
	foreach ($repos as $repo) {
		if (in_array($path, [$repo['path'], $repo['name']])) {
			return $repo['name'];
		}
		if (isset($repo['default'])) {
			$default = $repo['name'];
		}
	}

	/* Default */
	return $default;
}

/* Find the current or default package help file. */
function pkg_get_repo_help() {
	/* Get the current or the default repo name. */
	$saved_repo = pkg_get_repo_name(config_get_path('system/pkg_repo_conf_path'));

	$repos = pkg_list_repos();
	foreach ($repos as $repo) {
		if ($saved_repo == $repo['name']) {
			$repo_conf_path = $repo['path'];
			break;
		}
		if (isset($repo['default'])) {
			$repo_conf_path = $repo['path'];
		} elseif (!isset($repo_conf_path)) {
			$repo_conf_path = $repo['path'];
		}
	}

	if (!empty($repo_conf_path)) {
		$repo_ext_pos = strrpos($repo_conf_path, '.conf'); 
		if (($repo_ext_pos !== false) && (substr($repo_conf_path, $repo_ext_pos) == '.conf')) {
			$repo_help_path = substr($repo_conf_path, 0, $repo_ext_pos);
			if (!empty($repo_help_path)) {
				return "{$repo_help_path}.help";
			}
		}
	}

	/* Default */
	return '';
}

/* Switch between stable and devel repos */
function pkg_switch_repo() {
	global $g;

	safe_mkdir("/usr/local/etc/pkg/repos");
	/* Do not fetch new settings, only setup the repo pkg.conf. */
	mwexec("/usr/local/sbin/{$g['product_name']}-repo-setup -U");

	/* Update pfSense_version cache */
	mwexec_bg("/etc/rc.update_pkg_metadata now");
	return;
}

/*
 * Update the repository settings.
 */
function update_repos() {
	$product_name = g_get('product_name');
	$pipes = [];
	$dspec = [
		1 => ['pipe', 'w'], /* stdout */
		2 => ['pipe', 'w']  /* stderr */
	];
	$rc = -1;
	/* Default error message for failure cases. */
	$fail_error = [
		"error" => 1,
		"messages" => [gettext('Could not connect to Netgate servers. Please try again later.')]
	];

	/* Execute repoc with a full pkg style environment, including proxy
	 * configuration. */
	$process = proc_open(sprintf('/usr/local/sbin/%s-repoc -N', $product_name),
	    $dspec, $pipes, '/', pkg_env());

	/* Process failed to start */
	if (!is_resource($process)) {
		return $fail_error;
	}

	$timeout = 5; /* seconds */
	$stdout = '';
	do {
		$start = microtime(true);
		$r = ['stdout' => $pipes[1], 'stderr' => $pipes[2]];
		$w = $e = null;
		if (($n = stream_select($r, $w, $e, 0)) === false) {
			$result = $fail_error;
			goto error;
		} else if ($n > 0) {
			foreach ($r as $var => $fd) {
				$$var .= fread($fd, 4096);
			}
		}
		if (($timeout -= (microtime(true) - $start)) <= 0) {
			$result = $fail_error;
			goto error;
		}
	} while (!feof($pipes[1]) && !feof($pipes[2]));

	/* Get return code */
	$result = [
		"error" => proc_close($process),
		"messages" => []
	];

	/* Change stdout to be an array of lines */
	$stdout = explode("\n", trim($stdout));

	if ((count($stdout) > 1) &&
	    ($stdout[0] === 'Messages:')) {
		/* Copy over message content from the output. */
		$result['messages'] = array_merge($result['messages'], array_slice($stdout, 1));
	} elseif (!empty($stderr)) {
		$result['messages'][] = $stderr;
	}

error:
	if (is_resource($process)) {
		proc_close($process);
	}

	return $result;
}
?>
