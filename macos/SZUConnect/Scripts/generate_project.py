#!/usr/bin/env python3
"""Generate the dependency-free, two-target Xcode project. Does not build or run."""
import pathlib, json, plistlib
root = pathlib.Path(__file__).resolve().parents[1]
objects = {}
def add(kind, **kw):
    key = f'{len(objects)+1:024X}'
    objects[key] = dict(isa=kind, **kw)
    return key
shared_sources = [
    'AppModel.swift', 'CampusPhysicalCurl.cpp', 'CampusPhysicalNetwork.swift',
    'CampusPhysicalTransport.swift', 'ConnectionHealth.swift', 'ConnectionPolicy.swift',
    'ConnectivityPresentation.swift', 'DesignSystem.swift', 'DiagnosticContext.swift',
    'DiagnosticReportExport.swift', 'EventLogFile.swift', 'Generated/SharedCopy.swift',
    'Generated/SharedIcons.swift', 'Generated/SharedTokens.swift', 'InternetCheck.swift',
    'NetworkDescriptor.swift', 'NetworkIdentity.swift', 'NetworkLabels.swift',
    'NetworkMemory.swift', 'Onboarding.swift', 'OpenSourceLicenses.swift', 'PortalClient.swift',
    'ProxyAssistantConfig.swift', 'ProxyAssistantFiles.swift', 'ProxyEnvironment.swift',
    'Readiness.swift', 'RecoveryHolds.swift', 'SZUConnectApp.swift', 'SrunCore.cpp',
    'StatusPresenter+AppModel.swift', 'StatusPresenter.swift', 'WebsiteDiagnostics.swift',
    'WebsitePreferences.swift', 'WebsitePresetPresentation.swift', 'WiFiRecovery.swift',
]
mac_views = [
    'AppUninstall.swift', 'AppUninstallController.swift', 'AppUninstallLifecycle.swift',
    'ApplicationUpdates.swift', 'DashboardLayout.swift', 'DockVisibility.swift', 'LinkLine.swift',
    'LinkPresentation.swift', 'MacRelease.swift', 'MenuBarPanel.swift', 'PanelController.swift',
    'PanelControls.swift', 'PanelDetails.swift', 'PanelHistory.swift', 'PanelMotion.swift',
    'PanelNotifications.swift', 'PanelPreferences.swift', 'PanelSession.swift',
    'PanelSupport.swift', 'PanelTimeline.swift', 'PanelWalkthrough.swift',
    'ProxyAssistantPresentation.swift', 'ProxyAssistantView.swift', 'SingleInstance.swift',
    'StatusPanelMotion.swift', 'UninstallSheet.swift', 'UpdateInstaller.swift',
    'WiFiRecoveryView.swift',
]
ios_views = [
    'ConnectionOverview.swift', 'ConnectionPage.swift', 'ConnectionPageState.swift',
    'ContentView.swift', 'DashboardNavigation.swift', 'HelpDisclosureState.swift',
    'OnboardingView.swift', 'RecordsPage.swift', 'SampleRibbon.swift', 'SettingsPage.swift',
    'Sheets.swift',
]
sources = shared_sources + mac_views + ios_views
refs = [add('PBXFileReference', lastKnownFileType='sourcecode.cpp.cpp' if s.endswith('.cpp') else 'sourcecode.swift', path=s, sourceTree='<group>') for s in sources]
source_refs = dict(zip(sources, refs))
for header in ['SrunCore.h', 'CampusPhysicalCurl.h']:
    refs.append(add('PBXFileReference', lastKnownFileType='sourcecode.c.h',path=header,sourceTree='<group>'))
src_group = add('PBXGroup',children=refs,path='Sources',sourceTree='<group>')
assets = add('PBXFileReference',lastKnownFileType='folder.assetcatalog',path='Assets.xcassets',sourceTree='<group>')
legal_notice = add('PBXFileReference',lastKnownFileType='text',path='Resources/AutoSZUWeb-LICENSE.txt',sourceTree='<group>')
project_license = add('PBXFileReference',lastKnownFileType='text',path='../../LICENSE',sourceTree='<group>')
curl_license = add('PBXFileReference',lastKnownFileType='text',path='../../docs/licenses/curl-COPYING.txt',sourceTree='<group>')
products = add('PBXGroup',children=[],name='Products',sourceTree='<group>')
main = add('PBXGroup',children=[src_group,assets,legal_notice,project_license,curl_license,products],sourceTree='<group>')
base = {'CLANG_CXX_LANGUAGE_STANDARD':'c++17','CLANG_ENABLE_MODULES':'YES','SWIFT_VERSION':'5.0','SWIFT_OBJC_BRIDGING_HEADER':'Sources/SrunCore.h','SWIFT_EMIT_LOC_STRINGS':'NO','MARKETING_VERSION':'1.1.0','CURRENT_PROJECT_VERSION':'39','ENABLE_USER_SCRIPT_SANDBOXING':'YES','ASSETCATALOG_COMPILER_APPICON_NAME':'AppIcon'}
def configs(settings):
    result=[]
    for name in ['Debug','Release']:
        values = dict(settings)
        values.update({'SWIFT_OPTIMIZATION_LEVEL':'-Onone' if name=='Debug' else '-O','GCC_OPTIMIZATION_LEVEL':'0' if name=='Debug' else 's'})
        if name == 'Release' and settings.get('SDKROOT') == 'macosx':
            # Strip local symbols before signing and keep the dSYM outside the bundle.
            values.update(SWIFT_OPTIMIZATION_LEVEL='-Osize', SWIFT_COMPILATION_MODE='wholemodule',
                          DEBUG_INFORMATION_FORMAT='dwarf-with-dsym',
                          DEPLOYMENT_POSTPROCESSING='YES',
                          STRIP_INSTALLED_PRODUCT='YES', STRIP_STYLE='non-global')
        result.append(add('XCBuildConfiguration',buildSettings=values,name=name))
    return add('XCConfigurationList',buildConfigurations=result,defaultConfigurationIsVisible=0,defaultConfigurationName='Release')
targets=[]
for platform in ['macOS','iOS']:
    name='SZUConnect-'+platform
    product=add('PBXFileReference',explicitFileType='wrapper.application',includeInIndex=0,path='SZUConnect.app',sourceTree='BUILT_PRODUCTS_DIR')
    objects[products]['children'].append(product)
    target_sources = shared_sources + (mac_views if platform == 'macOS' else ios_views)
    phase = add('PBXSourcesBuildPhase', buildActionMask=2147483647,
                files=[add('PBXBuildFile', fileRef=source_refs[path]) for path in target_sources],
                runOnlyForDeploymentPostprocessing=0)
    resources = [assets, project_license, legal_notice] + ([curl_license] if platform == 'macOS' else [])
    res=add('PBXResourcesBuildPhase',buildActionMask=2147483647,files=[add('PBXBuildFile',fileRef=resource) for resource in resources],runOnlyForDeploymentPostprocessing=0)
    framework=add('PBXFrameworksBuildPhase',buildActionMask=2147483647,files=[],runOnlyForDeploymentPostprocessing=0)
    setting=dict(base,PRODUCT_NAME='SZUConnect',PRODUCT_BUNDLE_IDENTIFIER='local.SZUConnect.'+('mac' if platform=='macOS' else 'ios'),INFOPLIST_FILE='Info-'+platform+'.plist',CODE_SIGN_STYLE='Automatic',GENERATE_INFOPLIST_FILE='NO')
    if platform=='macOS':
        setting.update(MARKETING_VERSION='1.2.0',CURRENT_PROJECT_VERSION='69',ASSETCATALOG_COMPILER_APPICON_NAME='MacIconV2',SDKROOT='macosx',MACOSX_DEPLOYMENT_TARGET='14.0',SUPPORTED_PLATFORMS='macosx',CODE_SIGN_IDENTITY='-',ENABLE_HARDENED_RUNTIME='YES',CODE_SIGN_ENTITLEMENTS='SZUConnect-macOS.entitlements',ARCHS='$(ARCHS_STANDARD)',OTHER_LDFLAGS='$(inherited) -lcurl')
    else:
        setting.update(SDKROOT='iphoneos',IPHONEOS_DEPLOYMENT_TARGET='17.0',SUPPORTED_PLATFORMS='iphoneos iphonesimulator',TARGETED_DEVICE_FAMILY='1,2',SUPPORTS_MACCATALYST='NO',SUPPORTS_MAC_DESIGNED_FOR_IPHONE_IPAD='NO')
    target=add('PBXNativeTarget',buildConfigurationList=configs(setting),buildPhases=[phase,framework,res],buildRules=[],dependencies=[],name=name,productName='SZUConnect',productReference=product,productType='com.apple.product-type.application')
    targets.append(target)
project=add('PBXProject',attributes={'BuildIndependentTargetsInParallel':'YES','LastUpgradeCheck':'2660'},buildConfigurationList=configs({}),compatibilityVersion='Xcode 14.0',developmentRegion='zh-Hans',hasScannedForEncodings=0,knownRegions=['zh-Hans','en','Base'],mainGroup=main,productRefGroup=products,projectDirPath='',projectRoot='',targets=targets)
def fmt(obj, indent=0):
    if isinstance(obj,dict): return '{\n'+''.join('\t'*(indent+1)+json.dumps(k)+ ' = '+fmt(v,indent+1)+';\n' for k,v in obj.items())+'\t'*indent+'}'
    if isinstance(obj,list): return '('+', '.join(fmt(v,indent) for v in obj)+')'
    return str(obj) if isinstance(obj,int) else json.dumps(obj,ensure_ascii=False)
folder=root/'SZUConnect.xcodeproj'; folder.mkdir(exist_ok=True)
(folder/'project.pbxproj').write_text('// !$*UTF8*$!\n'+fmt(dict(archiveVersion=1,classes={},objectVersion=56,objects=objects,rootObject=project)))
schemes=folder/'xcshareddata'/'xcschemes'; schemes.mkdir(parents=True,exist_ok=True)
for target in targets:
    name=objects[target]['name']
    ref=f'<BuildableReference BuildableIdentifier="primary" BlueprintIdentifier="{target}" BuildableName="SZUConnect.app" BlueprintName="{name}" ReferencedContainer="container:SZUConnect.xcodeproj"/>'
    (schemes/(name+'.xcscheme')).write_text(f'''<?xml version="1.0" encoding="UTF-8"?>
<Scheme LastUpgradeVersion="2660" version="1.3"><BuildAction parallelizeBuildables="YES" buildImplicitDependencies="YES"><BuildActionEntries><BuildActionEntry buildForTesting="YES" buildForRunning="YES" buildForProfiling="YES" buildForArchiving="YES" buildForAnalyzing="YES">{ref}</BuildActionEntry></BuildActionEntries></BuildAction><LaunchAction buildConfiguration="Debug" selectedDebuggerIdentifier="Xcode.DebuggerFoundation.Debugger.LLDB" selectedLauncherIdentifier="Xcode.IDEFoundation.Launcher.LLDB" launchStyle="0" useCustomWorkingDirectory="NO" ignoresPersistentStateOnLaunch="NO" debugDocumentVersioning="YES" allowLocationSimulation="YES"><BuildableProductRunnable runnableDebuggingMode="0">{ref}</BuildableProductRunnable></LaunchAction><ProfileAction buildConfiguration="Release" shouldUseLaunchSchemeArgsEnv="YES" savedToolIdentifier="" useCustomWorkingDirectory="NO" debugDocumentVersioning="YES"><BuildableProductRunnable runnableDebuggingMode="0">{ref}</BuildableProductRunnable></ProfileAction><AnalyzeAction buildConfiguration="Debug"/><ArchiveAction buildConfiguration="Release" revealArchiveInOrganizer="YES"/></Scheme>''')
for platform in ['macOS','iOS']:
    info=dict(CFBundleDevelopmentRegion='zh-Hans',CFBundleDisplayName='深大随连',CFBundleExecutable='$(EXECUTABLE_NAME)',CFBundleIdentifier='$(PRODUCT_BUNDLE_IDENTIFIER)',CFBundleInfoDictionaryVersion='6.0',CFBundleName='深大随连',CFBundlePackageType='APPL',CFBundleShortVersionString='$(MARKETING_VERSION)',CFBundleVersion='$(CURRENT_PROJECT_VERSION)',NSLocalNetworkUsageDescription='检测或登录校园网时，用于访问校园网登录服务。',NSAppTransportSecurity={'NSAllowsLocalNetworking':True,'NSExceptionDomains':{'172.30.255.42':{'NSExceptionAllowsInsecureHTTPLoads':True},'www.msftconnecttest.com':{'NSExceptionAllowsInsecureHTTPLoads':True}}})
    if platform=='macOS': info.update(LSUIElement=True,LSMinimumSystemVersion='$(MACOSX_DEPLOYMENT_TARGET)',NSHighResolutionCapable=True,NSLocationUsageDescription='用于读取 Wi-Fi 名称，断线后找回已选的校园 Wi-Fi。',NSLocationWhenInUseUsageDescription='用于读取 Wi-Fi 名称，断线后找回已选的校园 Wi-Fi。',LSApplicationCategoryType='public.app-category.utilities')
    else: info.update(LSRequiresIPhoneOS=True,UIApplicationSceneManifest={'UIApplicationSupportsMultipleScenes':False,'UISceneConfigurations':{}},UILaunchScreen={},UISupportedInterfaceOrientations=['UIInterfaceOrientationPortrait','UIInterfaceOrientationLandscapeLeft','UIInterfaceOrientationLandscapeRight'],**{'UISupportedInterfaceOrientations~ipad':['UIInterfaceOrientationPortrait','UIInterfaceOrientationPortraitUpsideDown','UIInterfaceOrientationLandscapeLeft','UIInterfaceOrientationLandscapeRight']})
    (root/('Info-'+platform+'.plist')).write_bytes(plistlib.dumps(info))
(root/'SZUConnect-macOS.entitlements').write_bytes(plistlib.dumps({'com.apple.security.personal-information.location': True}))
print('Generated',folder)
