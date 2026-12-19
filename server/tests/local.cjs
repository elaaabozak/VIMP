const fs=require('fs'), path=require('path'), cp=require('child_process');
const root=fs.mkdtempSync('build/replication-');
const dir=path.join(root,'resources','check');
fs.mkdirSync(dir,{recursive:true});
fs.copyFileSync('build/neon/out/Server/Launch Server.exe',path.join(root,'server.exe'));
fs.writeFileSync(path.join(root,'server.cfg'),'master = 0\nsync_vehicles = off\nensure check\n');
fs.writeFileSync(path.join(dir,'fxmanifest.lua'),"fx_version 'cerulean'\ngame 'gta6'\nserver_script 'check.lua'\n");
fs.writeFileSync(path.join(dir,'check.lua'),`
assert(IsReplicationEnabled('vehicles') == false)
assert(IsReplicationEnabled('vehicle_damage') == false)
assert(SetReplicationEnabled('vehicles',true))
assert(IsReplicationEnabled('vehicle_damage'))
assert(SetReplicationEnabled('players',false) == false)
assert(not IsReplicationEnabled('appearance'))
assert(IsReplicationEnabled('props'))
assert(IsReplicationEnabled('time',4242) == nil)
assert(not pcall(SetReplicationEnabled,'players',true,0))
assert(not pcall(SetReplicationEnabled,'unknown',false))
print('SYNC_OK')
`);
const p=cp.spawnSync(path.resolve(root,'server.exe'),['--local','--no-setup','--port','49518'],{cwd:root,windowsHide:true,timeout:1800,encoding:'utf8'});
const log=fs.readFileSync(path.join(root,'server.log'),'utf8');
console.log(log.slice(0,600));if(!log.includes('SYNC_OK'))process.exitCode=1;
